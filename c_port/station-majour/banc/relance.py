"""Banc des relances de la Station C (propre au C : le Rust relance la Station au milieu de l'écriture
d'un firmware et attend les envois rclone ; écarts voulus, station/include/station/st_settings.h et
station-rinex/include/station/st_rinex_run.h). L'exécutable C seul, sur 127.0.0.1, avec un récepteur
simulé qui lit le fichier lentement (banc firmware.py) :
  - réglages, import, remise à zéro, conseil et correction refusés pendant l'écriture, rien n'est changé ;
  - durée de garde refusée elle aussi, donc rien d'effacé ; « Faire de la place » reste possible ;
  - relance demandée avant ou pendant l'écriture, arrêt (SIGTERM), mise à jour de la Station ou d'un
    autre récepteur ordonnée par le hub : le récepteur a reçu tout le fichier et
    l'opération est finie avant la sortie du programme ;
  - arrêt demandé : aucune autre écriture n'est acceptée avant la sortie ;
  - rotation de la clé du hub reçue pendant l'écriture : écrite après sa fin, puis relance ;
  - arrêt pendant le firmware ordonné par le hub, écrit au démarrage : il finit, puis sortie ;
  - réglage enregistré juste avant : l'écriture est refusée, rien ne part vers le récepteur ;
  - arrêt et relance pendant un envoi rclone lent, plusieurs heures en retard : sortie rapide, aucun
    autre envoi, tout est repris au démarrage suivant ;
  - page fermée dès le début de l'arrêt, même quand il attend une écriture RINEX.

À lancer dans un espace de noms réseau sans sortie (station-miseenroute/banc/sans-reseau).
Usage : python3 -I banc/relance.py <rtkc-station C> <faux_recepteur> [préfixe C…]"""
import base64
import http.client
import json
import os
import resource
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time

ICI = os.path.dirname(os.path.abspath(__file__))
# CPUB : même programme, construit avec la clé d'essai de publication (mise à jour par le hub).
CBIN, SIMU, CPUB = sys.argv[1], sys.argv[2], sys.argv[3]
PREFIXE = sys.argv[4:]
FAUX_RCLONE = os.path.join(ICI, '../../station-rinex/banc/faux-rclone')
RACINE = f'/tmp/essai-0/smj-rl-{os.getpid():07d}'
# Envoi rclone retenu ce temps ; la sortie doit prendre nettement moins (borne plus large sous un
# préfixe : valgrind ralentit tout, et l'envoi est retenu plus longtemps d'autant).
ENVOI_S = 120 if PREFIXE else 40
SORTIE_S = 60 if PREFIXE else 15
HEURES = 4  # heures en retard au départ
# Pause du récepteur simulé à chaque lecture de 32 Kio : le fichier doit être encore en route pendant
# tous les contrôles, donc plus lentement quand la Station l'est aussi (valgrind).
PAUSE = 0.12 if PREFIXE else 0.02
# Répétitions du tampon : l'écriture RINEX doit durer plusieurs secondes après l'arrêt (page_fermee).
GROS = 1000 if PREFIXE else 4000
# Mémoire rendue par la Station remplie d'octets : la relire se voit, même dans une bibliothèque.
os.environ['MALLOC_PERTURB_'] = '165'
VERROU = threading.Lock()
COMPTE = {'controles': 0, 'echecs': 0}


def charger(nom):
    """Définitions d'un autre banc (sans lancer son `main`)."""
    src = open(os.path.join(ICI, nom), encoding='utf-8').read()
    src = src[:src.rstrip().rfind('\nmain()')]
    ns = {'__name__': 'banc_' + nom, '__file__': os.path.join(ICI, nom)}
    argv = sys.argv
    sys.argv = [nom, CBIN, CBIN]
    try:
        exec(compile(src, nom, 'exec'), ns)
    finally:
        sys.argv = argv
    return ns


MF = charger('maintfw.py')
M, Sept, Faux = MF['M'], MF['Sept'], MF['Faux']
MF['RACINE'] = RACINE
RXJ = charger('rxjob.py')
SUF = bytes((i * 7 + 3) % 251 for i in range(251 * 1024)) * 32
SIMPLE = MF['CONFIG']
AVEC_HUB = SIMPLE + '''
[[hub]]
url = "http://127.0.0.1:{h}"
token_file = "{hub}"
telemetry = false
events = false
reports = false
{options}
'''
ENREGISTREMENT = '''
[[pipeline.output]]
kind = "rinex"
dir = "rinex"
keep_days = 3650
'''
AVEC_ENVOI = '''[station]
name = "Banc relance"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{rx}"

[[pipeline.output]]
kind = "rinex"
dir = "rinex"
push = "depot:rinex"
'''


def verifier(nom, vrai, detail=''):
    with VERROU:
        COMPTE['controles'] += 1
        if not vrai:
            COMPTE['echecs'] += 1
            print(f'ÉCHEC {nom} {str(detail)[:600]}')


class Lent:
    """Connexion lue lentement : le fichier met plusieurs secondes à partir."""

    def __init__(self, conn, pause):
        self.conn, self.pause = conn, pause

    def __getattr__(self, n):
        return getattr(self.conn, n)

    def recv(self, n):
        time.sleep(self.pause)
        return self.conn.recv(min(n, 32768))


class SeptLent(Sept):
    pause = PAUSE

    def servir(self, conn, rec):
        conn.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
        super().servir(Lent(conn, self.pause), rec)


class Banc:
    """Une Station C et son récepteur simulé."""

    def __init__(self, nom, config=SIMPLE, prefixe=None, fichiers=None, pause=PAUSE, binaire=CBIN):
        self.nom = nom

        def recepteur():
            r = SeptLent({'new_firmware': '4.15.0'}, SUF)
            r.pause = pause
            return r

        self.rx = Faux(recepteur)
        os.makedirs(os.path.join(RACINE, nom))
        for n, t in (fichiers or {}).items():
            with open(os.path.join(RACINE, nom, n), 'w') as f:
                f.write(t)
        with VERROU:  # le modèle de station.toml est une variable du banc maintfw.py
            MF['CONFIG'] = config
            self.s = MF['Station'](nom, binaire, (prefixe or []) + PREFIXE, self.rx)

    def json(self, chemin, corps):
        st, _, b = self.s.requete('POST', chemin, json.dumps(corps).encode(), {'Content-Type': 'application/json'})
        try:
            return st, json.loads(b)
        except ValueError:
            return st, {}

    def ecrire(self):
        st, _, r = self.s.flash('name=x.suf&confirm=true', SUF)
        return st, r

    def ecrire_apres(self, avant):
        """Envoie le fichier à la page sauf son dernier octet, appelle `avant`, puis finit : l'écriture
        commence aussitôt après, même quand la Station est lente (valgrind)."""
        s = self.s
        c = http.client.HTTPConnection('127.0.0.1', s.port, timeout=60)
        try:
            c.putrequest('POST', '/api/maintenance/firmware?name=x.suf&confirm=true', skip_host=True)
            for k, v in [('Host', f'127.0.0.1:{s.port}'), ('Origin', f'http://127.0.0.1:{s.port}'),
                         ('Cookie', f'rtkc_session={s.jeton}'), ('X-Setup-Code', s.code),
                         ('Content-Type', 'application/octet-stream'), ('Content-Length', str(len(SUF)))]:
                c.putheader(k, v)
            c.endheaders()
            c.send(SUF[:-1])
            r1 = avant()
            c.send(SUF[-1:])
            r = c.getresponse()
            return r1, (r.status, json.loads(r.read()))
        except (OSError, http.client.HTTPException, ValueError) as e:
            return (0, {}), (-1, type(e).__name__)
        finally:
            c.close()

    def en_cours(self):
        """Attend que le fichier soit en route."""
        fin = time.time() + 60
        while time.time() < fin and len(self.rx.rec) < 200000 and self.s.proc.poll() is None:
            time.sleep(0.05)
        return 200000 <= len(self.rx.rec) < len(SUF)

    def sortie(self, delai=180):
        try:
            return self.s.proc.wait(delai)
        except subprocess.TimeoutExpired:
            return None

    def fichier_entier(self):
        """Tout le fichier reçu, et l'opération menée au bout (ligne du journal, réussie)."""
        j = self.s.journal()
        verifier(f'{self.nom} : fichier reçu en entier', SUF in bytes(self.rx.rec),
                 f'{len(self.rx.rec)} octets sur {len(SUF)}')
        verifier(f'{self.nom} : opération finie avant la sortie', j and '"ok":true' in j.replace(' ', ''), j)

    def fin(self):
        if self.s.proc.poll() is None:
            self.s.arreter()
        self.rx.stop()


def refus():
    """Pendant l'écriture : aucun changement n'est pris ; la relance de la page est refusée."""
    b = Banc('refus', SIMPLE + ENREGISTREMENT)
    toml = os.path.join(b.s.dir, 'station.toml')
    vieux, recent = (os.path.join(b.s.dir, 'rinex', time.strftime('%Y%m%d', time.gmtime(time.time() - j * 86400)),
                                  'essai_MO.rnx') for j in (60, 5))
    for f in (vieux, recent):
        os.makedirs(os.path.dirname(f))
        with open(f, 'w') as h:
            h.write('essai\n')
    b.s.ouvrir()
    avant = open(toml).read()
    nom = {'op': 'station_name', 'name': 'Autre nom'}
    st, r = b.ecrire()
    verifier('refus : écriture acceptée', st == 202, (st, r))
    verifier('refus : écriture en cours', b.en_cours())
    for chemin, corps in [
        ('/api/settings/apply', {'change': nom}),
        ('/api/vigie/settings/apply', {'changes': [nom]}),
        ('/api/settings/apply', {'change': {'op': 'recording_set', 'pipeline': 'base', 'index': 0, 'keep_days': 1,
                                            'dir': 'rinex'}}),
        ('/api/vigie/restauration/appliquer', {'file_b64': base64.b64encode(avant.encode()).decode(), 'apercu': '', 'choix': {}}),
        ('/api/vigie/reset', {'confirm': True}),
        ('/api/advice/apply', {'finding': 'x', 'patch': {'op': 'drop_types', 'types': [1077]}}),
        ('/api/correction/apply', {'delta_enu_m': [0.0, 0.0, 0.0]}),
        ('/api/system/restart', {'action': 'restart'}),
    ]:
        st, r = b.json(chemin, corps)
        verifier(f'refus : {chemin}', st == 409 and r.get('code') == 'maintenance_busy', (st, r))
    # La durée de garde n'a pas changé : rien n'est effacé. « Faire de la place », lui, ne touche pas au récepteur.
    verifier('refus : enregistrements gardés', os.path.exists(vieux) and os.path.exists(recent))
    st, r = b.json('/api/records/purge', {'older_than_days': 30, 'confirm': True})
    verifier('purge pendant l\'écriture : acceptée', st == 200, (st, r))
    verifier('purge pendant l\'écriture : vieux jour seul', not os.path.exists(vieux) and os.path.exists(recent))
    verifier('refus : toujours en cours', len(b.rx.rec) < len(SUF))
    verifier('refus : station.toml inchangé', open(toml).read() == avant)
    v = b.s.attendre(120)
    verifier('refus : écriture finie, Station en marche',
             b.s.proc.poll() is None and v['flash']['state'] == 'installed', v)
    b.fichier_entier()
    st, r = b.json('/api/settings/apply', {'change': nom})
    verifier('refus : le réglage passe ensuite', st == 202 and r.get('applied') is True, (st, r))
    verifier('refus : relance après le réglage', b.sortie() == 76, b.s.proc.returncode)
    b.fin()


def relance_puis_ecriture():
    """Relance demandée (dans 2 s), écriture lancée aussitôt : la relance attend la fin."""
    b = Banc('relance-ecriture')
    b.s.ouvrir()
    un, deux = b.ecrire_apres(lambda: b.json('/api/system/restart', {'action': 'restart'}))
    verifier('relance-ecriture : relance acceptée', un[0] == 202, un)
    st, r = deux
    verifier('relance-ecriture : écriture acceptée', st == 202, (st, r))
    verifier('relance-ecriture : code de sortie', b.sortie() == 76, b.s.proc.returncode)
    b.fichier_entier()
    b.fin()


def reglage_puis_ecriture():
    """Réglage enregistré, la Station va redémarrer : l'écriture est refusée, rien ne part."""
    b = Banc('reglage-ecriture')
    b.s.ouvrir()
    change = {'change': {'op': 'station_name', 'name': 'Autre nom'}}
    un, deux = b.ecrire_apres(lambda: b.json('/api/settings/apply', change))
    verifier('reglage-ecriture : réglage pris', un[0] == 202, un)
    st, r = deux
    verifier('reglage-ecriture : écriture refusée', st == 422 and r.get('code') == 'firmware_refused', (st, r))
    verifier('reglage-ecriture : code de sortie', b.sortie() == 76, b.s.proc.returncode)
    verifier('reglage-ecriture : rien envoyé au récepteur', not b.rx.rec, bytes(b.rx.rec[:80]))
    b.fin()


def arret():
    """SIGTERM pendant l'écriture : elle finit, puis sortie normale ; systemd est prévenu."""
    p = os.path.join(RACINE, 'notify')
    s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    s.bind(p)
    s.settimeout(0.5)
    b = Banc('arret', prefixe=['env', f'NOTIFY_SOCKET={p}'])
    b.s.ouvrir()
    st, r = b.ecrire()
    verifier('arret : écriture acceptée', st == 202, (st, r))
    verifier('arret : écriture en cours', b.en_cours())
    b.s.proc.send_signal(signal.SIGTERM)
    vus, encore = b'', []
    fin = time.time() + 180
    while b.s.proc.poll() is None and time.time() < fin:
        if SUF in bytes(b.rx.rec):  # l'opération se termine : une autre écriture repousserait l'arrêt
            encore.append(b.ecrire()[0])
            continue
        try:
            vus += s.recv(4096) + b'\n'
        except socket.timeout:
            pass
    verifier('arret : code de sortie', b.s.proc.poll() == 0, b.s.proc.returncode)
    verifier('arret : délai de systemd prolongé', b'EXTEND_TIMEOUT_USEC=' in vus, vus)
    verifier('arret : aucune autre écriture acceptée', encore and 202 not in encore, encore)
    b.fichier_entier()
    b.fin()
    s.close()


def avec_hub(nom, hub, options):
    """station.toml avec une liaison vers ce faux hub."""
    jeton = os.path.join(RACINE, f'jeton-{nom}')
    with open(jeton, 'w') as f:
        f.write('st1.banc.secret\n')
    os.chmod(jeton, 0o600)
    return AVEC_HUB.replace('{h}', str(hub.port)).replace('{hub}', jeton).replace('{options}', options)


def ordre_du_hub(nom, scripts, options, cle_etat, code, binaire=CBIN):
    """Écriture depuis la page (plus longue que la période de lecture du hub), et un ordre du hub qui
    demande de relancer la Station : il attend la fin, puis la relance se fait."""
    hub = M['FauxHub'](scripts)
    b = Banc(nom, avec_hub(nom, hub, options), fichiers=M['CHOIX_TOUTES'], pause=0.16, binaire=binaire)
    b.s.ouvrir()
    st, r = b.ecrire()
    verifier(f'{nom} : écriture acceptée', st == 202, (st, r))
    verifier(f'{nom} : écriture en cours', b.en_cours())
    vus = []
    fin = time.time() + 240
    while b.s.proc.poll() is None and time.time() < fin:
        try:
            u = json.loads(b.s.requete('GET', '/api/status')[2])['hubs'][0][cle_etat] or {}
            vus.append((u.get('state'), u.get('reason')))
        except (ValueError, KeyError, IndexError, TypeError):
            pass
        time.sleep(0.2)
    verifier(f'{nom} : ordre remis à la fin de l\'écriture',
             ('waiting', 'écriture du firmware d\'un récepteur en cours') in vus, set(vus))
    verifier(f'{nom} : code de sortie', b.s.proc.poll() == code, b.s.proc.returncode)
    b.fichier_entier()
    hub.fin.set()
    b.fin()


def mise_a_jour_du_hub():
    """Mise à jour de la Station (plan regardé toutes les 30 s)."""
    exe = open(CPUB, 'rb').read()
    # lue par le seul programme d'essai ; les autres l'ignorent
    os.environ['ESSAI_PUBLICATION'] = M['PROJET']['PUBLIQUE']
    ordre_du_hub('hub-station', {M['UPD']: [M['rep'](200, M['plan'](exe))],
                                 M['BINAIRE']: [M['rep'](200, exe, brut=True)]},
                 f'update = true\nupdate_min_uptime_s = 0\nupdate_signing_key = "{M["PUB"]}"', 'update', 75,
                 binaire=CPUB)


def firmware_du_hub():
    """Firmware d'un autre récepteur (ordre regardé toutes les 10 s). La tâche est seulement déposée :
    son exécution au redémarrage est essayée par le banc rxjob.py."""
    fichier = RXJ['SUF']
    ordre_du_hub('hub-recepteur', {RXJ['RX']: [M['rep'](200, RXJ['ordre'](fichier))],
                                   RXJ['RX'] + '/7/file': [M['rep'](200, fichier, brut=True)],
                                   f'POST {RXJ["RX"]}/7/report': [M['rep'](202, {'accepted': True})]},
                 'update = false\nreceiver_updates = true\nreceiver_target = "tcp:127.0.0.1:1"\n'
                 f'update_signing_key = "{RXJ["PUB"]}"', 'receiver_update', 77)


def firmware_au_demarrage():
    """Firmware ordonné par le hub, écrit au démarrage avant l'ouverture des entrées : un arrêt demandé
    pendant l'écriture attend sa fin ; le résultat est gardé pour le hub."""
    nom = 'demarrage'
    hub = M['FauxHub']({RXJ['RX']: [M['rep'](200, RXJ['ordre'](SUF))],
                        RXJ['RX'] + '/7/file': [M['rep'](200, SUF, brut=True)],
                        f'POST {RXJ["RX"]}/7/report': [M['rep'](202, {'accepted': True})]})
    b = Banc(nom, avec_hub(nom, hub, 'update = false\nreceiver_updates = true\n'
                           'receiver_target = "tcp:127.0.0.1:{rx}"\n'
                           f'update_signing_key = "{RXJ["PUB"]}"'), pause=0.12)
    verifier(f'{nom} : tâche déposée, relance', b.sortie(240) == 77, b.s.proc.returncode)
    verifier(f'{nom} : rien envoyé avant la relance', not b.rx.rec)
    p = os.path.join(RACINE, 'notify-dem')
    s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    s.bind(p)
    s.settimeout(0.5)
    b.s.proc = subprocess.Popen(PREFIXE + [CBIN, '--config', os.path.join(b.s.dir, 'station.toml')],
                                env=dict(os.environ, STATION_BASE_DIR=b.s.dir, NOTIFY_SOCKET=p), cwd=b.s.dir,
                                stdout=b.s.log, stderr=b.s.log)
    verifier(f'{nom} : écriture en cours', b.en_cours())
    b.s.proc.send_signal(signal.SIGTERM)
    vus = b''
    fin = time.time() + 180
    while b.s.proc.poll() is None and time.time() < fin:
        try:
            vus += s.recv(4096) + b'\n'
        except socket.timeout:
            pass
    verifier(f'{nom} : code de sortie', b.s.proc.poll() == 0, b.s.proc.returncode)
    verifier(f'{nom} : délai de systemd prolongé', b'EXTEND_TIMEOUT_USEC=' in vus, vus)
    b.fichier_entier()
    res = os.path.join(b.s.dir, 'receiver', 'result-7.json')
    etat = json.load(open(res)).get('state') if os.path.exists(res) else None
    verifier(f'{nom} : résultat gardé pour le hub', etat == 'installed', etat)
    hub.fin.set()
    b.fin()
    s.close()


def rotation():
    """Rotation signée de la clé du hub, lue pendant l'écriture : station.toml ne change qu'après."""
    nom = 'rotation'
    pub = [M['PUB'], 'ed25519:' + base64.b64encode(M['AUTRE'].public_key().public_bytes_raw()).decode()]
    d = {'kind': 'rtkc-update-key-rotation', 'hub_instance_id': 'hub-banc', 'seq': 1, 'old_key': pub[0],
         'new_key': pub[1], 'rotated_at_utc': '2026-11-08T00:00:00Z'}
    sig = ['ed25519:' + base64.b64encode(c.sign(M['canonique'](d))).decode() for c in (M['CLE'], M['AUTRE'])]
    chaine = [{'statement': d, 'signature_old': sig[0], 'signature_new': sig[1]}]
    # `meta` refusée tant que l'écriture n'a pas commencé : la Station la relit.
    hub = M['FauxHub']({'/api/v1/meta': [M['rep'](500, {'code': 'essai', 'error': 'plus tard'})]})
    b = Banc(nom, avec_hub(nom, hub, f'update = false\nupdate_signing_key = "{pub[0]}"'), pause=0.16)
    toml = os.path.join(b.s.dir, 'station.toml')
    b.s.ouvrir()
    st, r = b.ecrire()
    verifier(f'{nom} : écriture acceptée', st == 202, (st, r))
    verifier(f'{nom} : écriture en cours', b.en_cours())
    avant = open(toml).read()
    hub.scripts['/api/v1/meta'] = [M['rep'](200, dict(M['META'], update_key_rotations=chaine))]
    vu = len(hub.recu)
    lues, change = 0, False
    fin = time.time() + 240
    while b.s.proc.poll() is None and time.time() < fin:
        texte = open(toml).read()
        if len(b.rx.rec) < len(SUF):
            change |= texte != avant
            lues = sum(k == '/api/v1/meta' for k, _ in hub.recu[vu:])
        time.sleep(0.1)
    verifier(f'{nom} : rotation reçue pendant l\'écriture', lues >= 1, lues)
    verifier(f'{nom} : station.toml inchangé pendant l\'écriture', not change)
    verifier(f'{nom} : code de sortie', b.s.proc.poll() == 76, b.s.proc.returncode)
    verifier(f'{nom} : nouvelle clé enregistrée ensuite', f'update_signing_key = "{pub[1]}"' in open(toml).read())
    b.fichier_entier()
    hub.fin.set()
    b.fin()


def tampons(dossier, n=1, fois=1):
    """Tampons RTCM lisibles de `n` heures passées : 4 s du récepteur simulé, rangées 1 à `n` semaines
    plus tôt (le RTCM ne porte que le temps de la semaine) et répétées `fois` fois."""
    port = M['port_libre']()
    p = subprocess.Popen([SIMU, 'rtcm', '7', str(port)], stderr=subprocess.DEVNULL)
    try:
        fin = time.time() + 30
        while True:
            try:
                c = socket.create_connection(('127.0.0.1', port), timeout=5)
                break
            except OSError:
                if time.time() > fin:
                    raise
                time.sleep(0.1)
        while time.time() % 3600 > 3590 or time.time() % 3600 < 2:
            time.sleep(0.5)  # pas à cheval sur deux heures
        heure = int(time.time()) // 3600 * 3600
        data = b''
        fin = time.time() + 5
        while time.time() < fin:
            data += c.recv(65536)
        c.close()
    finally:
        p.terminate()
        p.wait()
    chemins = []
    for k in range(1, n + 1):
        h = heure - k * 7 * 86400
        chemin = os.path.join(dossier, 'rinex', time.strftime('%Y%m%d', time.gmtime(h)), f'.spool-{h}.rtcm')
        os.makedirs(os.path.dirname(chemin))
        with open(chemin, 'wb') as f:
            for _ in range(fois):
                f.write(data)
        chemins.append(chemin)
    return chemins


def page_fermee():
    """Arrêt pendant l'écriture d'un gros fichier RINEX, que la sortie attend encore : la page se ferme
    dès le début de l'arrêt. Une réponse donnée ensuite lirait des données déjà libérées. L'essai ne
    dit quelque chose que si l'arrêt dure : sinon il est refait avec un fichier quatre fois plus gros."""
    duree, fois = 0, GROS
    for k in range(4):
        duree = arret_page(os.path.join(RACINE, f'page{k}'), fois)
        if duree > 1.5:
            break
        fois *= 4
    verifier('page : l\'arrêt attend l\'écriture RINEX (essai concluant)', duree > 1.5, f'{duree:.1f} s')


def accueil_refuse(s):
    """Plus de descripteur libre le temps d'une connexion : la page n'accueille plus pendant une demi-seconde.
    L'arrêt demandé dans ce délai ferme l'écoute, que la reprise de l'accueil ne doit plus toucher."""
    pid, avant = s.proc.pid, resource.prlimit(s.proc.pid, resource.RLIMIT_NOFILE)
    journal = os.path.join(s.dir, 'station.log')
    dit = lambda: 'connexion non acceptée' in open(journal, errors='replace').read()
    resource.prlimit(pid, resource.RLIMIT_NOFILE, (3, avant[1]))
    c = socket.create_connection(('127.0.0.1', s.port), timeout=10)
    fin = time.time() + 5
    while time.time() < fin and not dit():
        time.sleep(0.02)
    resource.prlimit(pid, resource.RLIMIT_NOFILE, avant)
    verifier('page : accueil refusé juste avant l\'arrêt', dit())
    return c


def attendre_page(s, p):
    """État de la page. Sous un préfixe (valgrind), les scénarios du banc tournent ensemble et une page
    peut dépasser le délai d'une demande : redemander, 300 s au plus. Sinon, une seule demande."""
    fin = time.time() + (300 if PREFIXE else 0)
    st = s.requete('GET', p)[0]
    while st == -1 and time.time() < fin:
        time.sleep(0.5)
        st = s.requete('GET', p)[0]
    return st


def arret_page(d, fois):
    """Une vie de la Station avec ce tampon ; durée de son arrêt."""
    os.makedirs(d)
    tampons(d, 1, fois)
    rx = Faux(lambda: SeptLent({}, b''))
    with VERROU:
        MF['CONFIG'] = AVEC_ENVOI.replace('"rinex"\npush = "depot:rinex"', f'"{d}/rinex"')
        s = MF['Station'](os.path.join(os.path.basename(d), 'vie'), CBIN, PREFIXE, rx)
    s.requete('POST', '/api/login/setup', b'{"password":"motdepasse-du-banc"}', {'Content-Type': 'application/json'})
    pages = ('/api/settings', '/api/devices', '/api/status')
    for p in pages:
        st = attendre_page(s, p)
        verifier(f'page : {p} répond avant l\'arrêt', st == 200, st)
    muette = None if PREFIXE else accueil_refuse(s)
    s.proc.send_signal(signal.SIGTERM)
    t0 = time.time()
    time.sleep(0.5)
    servies = []
    while s.proc.poll() is None and time.time() < t0 + 600:
        for p in pages:
            st = s.requete('GET', p)[0]
            if st != -1:
                servies.append((p, st, round(time.time() - t0, 1)))
        time.sleep(0.05)
    duree = time.time() - t0
    verifier('page : aucune demande servie pendant l\'arrêt', not servies, (len(servies), servies[:4]))
    verifier('page : code de sortie', s.proc.poll() == 0, s.proc.returncode)
    if muette:
        muette.close()
    s.arreter()
    rx.stop()
    shutil.rmtree(d, ignore_errors=True)
    return duree


def envoi():
    """Arrêt puis relance pendant un envoi rclone lent, plusieurs heures en retard : sortie rapide, aucun
    autre envoi, reprise de toutes les heures au démarrage."""
    d = os.path.join(RACINE, 'envoi')
    depot = os.path.join(d, 'depot-simule')
    os.makedirs(os.path.join(d, 'bin'))
    os.makedirs(depot)
    os.symlink(os.path.abspath(FAUX_RCLONE), os.path.join(d, 'bin', 'rclone'))
    sp = tampons(d, HEURES)
    gardes = lambda: sum(os.path.exists(x) for x in sp)
    env = ['env', f'PATH={d}/bin:/usr/bin:/bin', f'FAUX_RCLONE_DIR={depot}']
    log = os.path.join(depot, 'rclone.log')
    lignes = lambda: open(log).read().count('\n') if os.path.exists(log) else 0
    base = 0
    for k, (nom, code) in enumerate([('arrêt', 0), ('relance', 76), ('reprise', 0)]):
        with open(os.path.join(depot, 'ctl'), 'w') as f:
            f.write('' if nom == 'reprise' else f'sleep {ENVOI_S}\n')
        rx = Faux(lambda: SeptLent({}, b''))
        MF['RACINE'], vie = d, f'vie{k}'
        os.makedirs(os.path.join(d, vie))
        os.symlink(os.path.join(d, 'rinex'), os.path.join(d, vie, 'rinex'))
        with VERROU:
            MF['CONFIG'] = AVEC_ENVOI.replace('"rinex"\npush', f'"{d}/rinex"\npush')
            s = MF['Station'](vie, CBIN, env + PREFIXE, rx)
            MF['RACINE'] = RACINE
        fin = time.time() + 120
        while time.time() < fin and s.proc.poll() is None and lignes() == base:
            time.sleep(0.1)
        verifier(f'envoi, {nom} : envoi lancé', lignes() > base, open(os.path.join(s.dir, 'station.log')).read())
        if nom == 'reprise':
            while time.time() < fin and gardes():
                time.sleep(0.1)
            verifier('envoi : tampons rendus après la reprise', not gardes(), gardes())
            recus = [n for _, _, l in os.walk(os.path.join(depot, 'depot')) for n in l]
            verifier('envoi : fichiers au dépôt après la reprise', len(recus) >= HEURES, recus)
            s.arreter()
            rx.stop()
            continue
        base = lignes()
        t0 = time.time()
        if nom == 'arrêt':
            s.proc.send_signal(signal.SIGTERM)
        else:
            js = {'Content-Type': 'application/json'}
            s.requete('POST', '/api/login/setup', b'{"password":"motdepasse-du-banc"}', js)
            t0 = time.time()
            st, _, r = s.requete('POST', '/api/system/restart', b'{"action":"restart"}', js)
            verifier('envoi : relance acceptée', st == 202, (st, r))
        while s.proc.poll() is None and time.time() < t0 + ENVOI_S * 3:
            s.requete('GET', '/api/status')  # la page ne répond plus, elle ne fait pas tomber le programme
            time.sleep(0.05)
        duree = time.time() - t0
        verifier(f'envoi, {nom} : sortie sans attendre rclone', duree < SORTIE_S, f'{duree:.1f} s')
        verifier(f'envoi, {nom} : code de sortie', s.proc.poll() == code, s.proc.returncode)
        verifier(f'envoi, {nom} : aucun autre envoi lancé', lignes() == base, lignes() - base)
        verifier(f'envoi, {nom} : tampons gardés', gardes() == HEURES, gardes())
        if s.proc.poll() is None:
            s.proc.kill()
        s.arreter()
        rx.stop()


def main():
    os.makedirs(RACINE)
    fautes = []

    def un(f):
        try:
            f()
        except Exception as e:  # un scénario qui tombe est un échec, pas un silence
            fautes.append(f'{f.__name__} : {type(e).__name__} {e}')

    fils = [threading.Thread(target=un, args=(f,))
            for f in (refus, relance_puis_ecriture, reglage_puis_ecriture, arret, mise_a_jour_du_hub,
                      firmware_du_hub, firmware_au_demarrage, rotation)]
    for f in fils:
        f.start()
    for f in fils:
        f.join()
    un(page_fermee)
    un(envoi)  # à part : il change le dossier du banc maintfw.py
    for f in fautes:
        verifier('scénario ' + f, False)
    print('banc des relances (firmware en cours, envois) : '
          f'{COMPTE["controles"]} contrôles, {COMPTE["echecs"]} échecs')
    if COMPTE['echecs'] == 0:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['echecs'] else 0)


main()
