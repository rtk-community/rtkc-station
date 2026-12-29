#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Réserve du disque, avec la vraie Station C et un récepteur simulé, sur un petit disque en mémoire.

    unshare -rnm … python3 -I reserve.py --station <rtkc-station> --faux-recepteur <faux_recepteur>

Le disque porte les réglages, les journaux et les enregistrements, comme la carte d'une petite machine. Des
enregistrements RTCM brut, RINEX, puis les deux, le remplissent. La place libre et la diffusion sont suivies sans arrêt :
  - la réserve (un cinquième de ce petit disque) n'est jamais entamée par les enregistrements ;
  - la diffusion ne s'arrête et ne ralentit jamais ;
  - pendant la pause, un réglage s'enregistre et le journal des états s'écrit ;
  - un autre programme prend tout le reste : un jour s'efface depuis la page, la diffusion continue ;
  - la Station redémarre, même tuée, et les enregistrements restent en pause ;
  - la place revient : ils reprennent seuls, dans la réserve toujours intacte.

Puis les enregistrements sont réglés sur un second disque, démonté en marche : rien ne s'écrit à sa place sur la carte,
même après un redémarrage ; la diffusion continue ; il revient, ils reprennent seuls ; et l'accord donné par la page
suffit pour enregistrer sur la carte.

Code de sortie : 0 si tout est conforme, 1 sinon. Durée : sept minutes environ."""
import argparse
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

HOTE = '127.0.0.1'
MO = 1000 * 1000
DISQUE = 48 * (1 << 20)
MOTIF = 'enregistrement en pause : disque presque plein'
ABSENT = 'enregistrement en pause : disque absent, rien n\'est écrit à sa place'
SANS_PROXY = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def port():
    with socket.socket() as s:
        s.bind((HOTE, 0))
        return s.getsockname()[1]


def libre(dossier):
    v = os.statvfs(dossier)
    return v.f_bavail * v.f_frsize


class Suivi(threading.Thread):
    """Place libre la plus basse, et plus long silence de la diffusion."""

    def __init__(self, dossier, sortie):
        super().__init__(daemon=True)
        self.dossier, self.sortie, self.fini = dossier, sortie, False
        self.bas, self.silence, self.recu, self.vu = libre(dossier), 0.0, 0, None

    def run(self):
        s = None
        while not self.fini:
            self.bas = min(self.bas, libre(self.dossier))
            try:
                if s is None:
                    s = socket.create_connection((HOTE, self.sortie), 2)
                    s.settimeout(0.2)
                b = s.recv(65536)
                if not b:
                    raise OSError('fin')
                t = time.monotonic()
                if self.vu is not None:
                    self.silence = max(self.silence, t - self.vu)
                self.vu = t
                self.recu += len(b)
            except TimeoutError:
                continue
            except OSError:
                if s is not None:
                    s.close()
                s = None
                time.sleep(0.1)

    def relever(self):
        """Mesures depuis le relevé précédent : (place libre la plus basse, silence le plus long)."""
        t = time.monotonic()
        r = (self.bas, max(self.silence, t - self.vu if self.vu else 1e9))
        self.bas, self.silence = libre(self.dossier), 0.0
        return r

    def oublier(self):
        """Redémarrage de la Station : la coupure n'est pas comptée."""
        self.vu, self.silence = None, 0.0


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    a.add_argument('--ext4', type=int, metavar='MIO', help='disque ext4 en boucle de cette taille, et Station lancée par un compte sans '
                   'privilège : demande le vrai root, avec « unshare -nm »')
    a.add_argument('--partie', choices=('place', 'disque'), help='une seule des deux parties')
    o = a.parse_args()
    dossier, procs, ecarts = tempfile.mkdtemp(prefix='reserve-'), [], []
    image, compte = dossier + '.img', None
    if o.ext4:
        with open(image, 'wb') as f:
            f.truncate(o.ext4 << 20)
        subprocess.run(['mke2fs', '-q', '-t', 'ext4', image], check=True)
        subprocess.run(['mount', '-o', 'loop', image, dossier], check=True)
        os.rmdir(os.path.join(dossier, 'lost+found'))
        compte = 65534
        programmes = tempfile.mkdtemp(prefix='reserve-programme-')
        os.chmod(programmes, 0o755)
        o.station = shutil.copy2(o.station, programmes)
        os.chown(dossier, compte, compte)
    else:
        subprocess.run(['mount', '-t', 'tmpfs', '-o', f'size={DISQUE}', 'tmpfs', dossier], check=True)
    entree, sortie, api = port(), port(), port()
    journal = tempfile.TemporaryFile()

    def controle(vrai, quoi):
        print(('ok    ' if vrai else 'ÉCART ') + quoi, flush=True)
        if not vrai:
            ecarts.append(quoi)

    def attendre(condition, delai):
        fin = time.monotonic() + delai
        while time.monotonic() < fin:
            try:
                v = condition()
            except (OSError, ValueError):
                v = None
            if v:
                return v
            time.sleep(0.2)
        return None

    def lire(chemin):
        with SANS_PROXY.open(f'http://{HOTE}:{api}{chemin}', timeout=5) as r:
            return json.load(r)

    def regler(corps, route='/api/vigie/settings'):
        q = urllib.request.Request(f'http://{HOTE}:{api}{route}', json.dumps(corps).encode(),
                                   {'Content-Type': 'application/json', 'Origin': f'http://{HOTE}:{api}'})
        try:
            with SANS_PROXY.open(q, timeout=10) as r:
                return r.status
        except urllib.error.HTTPError as e:
            return e.code
        except OSError as e:
            return str(e)

    def enregistrements():
        return [s for s in lire('/api/status')['pipelines'][0]['outputs'] if s['label'].startswith(('fichiers', 'rinex'))]

    def en_pause(motif=MOTIF):
        return all(s['state'] == 'error' and s['last_error'] == motif for s in enregistrements())

    def en_marche():
        return all(s['state'] == 'writing' for s in enregistrements())

    def octets(ou='e'):
        return sum(os.path.getsize(os.path.join(r, n)) for r, _, noms in os.walk(os.path.join(dossier, ou)) for n in noms)

    def lancer():
        p = subprocess.Popen([os.path.abspath(o.station), '--config', chemin], cwd=dossier, stdout=subprocess.DEVNULL,
                             stderr=journal, env=dict(os.environ, ST_HORLOGE_ETAT='synchro'), user=compte, group=compte,
                             extra_groups=[] if compte else None)
        procs.append(p)
        return p

    def configurer(brut, rinex, ou='e'):
        with open(chemin, 'w', encoding='utf-8') as f:
            f.write(f'[station]\nname = "essai"\n[api]\nlisten = "{HOTE}:{api}"\n[[pipeline]]\nid = "base"\n'
                    f'[[pipeline.input]]\nkind = "tcp"\naddress = "{HOTE}:{entree}"\n'
                    f'[[pipeline.output]]\nkind = "tcp_server"\nlisten = "{HOTE}:{sortie}"\n')
            for k in range(brut):  # plusieurs enregistrements : le disque se remplit vite
                f.write(f'[[pipeline.output]]\nkind = "file"\ndir = "{ou}/brut{k}"\nkeep_days = 90\n')
            for k in range(rinex):
                f.write(f'[[pipeline.output]]\nkind = "rinex"\ndir = "{ou}/rinex{k}"\nkeep_days = 90\ninterval_s = 1\n'
                        f'gzip = {"true" if k % 2 else "false"}\n')
        os.chmod(chemin, 0o600)
        if compte:
            os.chown(chemin, compte, compte)

    def lester(nom, reste):
        """Autre fichier de la machine, jusqu'à ne laisser que `reste` octets."""
        with open(os.path.join(dossier, nom), 'wb') as f:
            n = libre(dossier) - reste
            try:
                while n > 0:
                    n -= f.write(b'\0' * min(n, MO))
                f.flush()
                os.fsync(f.fileno())
            except OSError:
                pass
    try:
        chemin = os.path.join(dossier, 'station.toml')
        v = os.statvfs(dossier)
        # Réserve attendue : un cinquième de ce petit disque (st_place_reserve).
        reserve = (v.f_blocks - v.f_bfree + v.f_bavail) * v.f_frsize // 5
        procs.append(subprocess.Popen([os.path.abspath(o.faux_recepteur), 'rtcm', '11', str(entree)],
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        suivi = Suivi(dossier, sortie)
        suivi.start()

        def debit(ou='e'):
            """Octets enregistrés en 10 secondes."""
            a, t = octets(ou), time.monotonic()
            time.sleep(5)
            return (octets(ou) - a) / (time.monotonic() - t) * 10
        if o.partie != 'disque':
            for quoi, brut, rinex in (('RTCM brut seul', 24, 0), ('RINEX seul', 0, 24), ('RTCM brut et RINEX', 16, 8)):
                configurer(brut, rinex)
                shutil.rmtree(os.path.join(dossier, 'e'), ignore_errors=True)
                for nom in ('machine', 'place'):
                    if os.path.exists(os.path.join(dossier, nom)):
                        os.unlink(os.path.join(dossier, nom))
                suivi.oublier()
                station = lancer()
                controle(bool(attendre(lambda: suivi.vu and octets() > 0, 60)), f'{quoi} : diffusion et enregistrement')
                marge = debit()
                lester('place', libre(dossier) - max(8 * MO, int(0.4 * reserve)))  # à rendre plus tard
                lester('machine', reserve + MO)
                suivi.relever()
                controle(bool(attendre(en_pause, 150)), f'{quoi} : réserve atteinte, en pause')
                avant = octets()
                time.sleep(15)
                bas, silence = suivi.relever()
                controle(bas >= reserve - marge, f'{quoi} : réserve entière, à 10 s de débit près ({bas} libres au plus bas, réserve {reserve}, '
                         f'{marge:.0f} en 10 s)')
                controle(silence < 3, f'{quoi} : diffusion sans trou ({silence:.1f} s au plus)')
                controle(octets() == avant, f'{quoi} : pendant la pause, rien de plus n\'est enregistré')
                if quoi != 'RTCM brut et RINEX':
                    station.send_signal(signal.SIGTERM)
                    controle(station.wait(60) == 0, f'{quoi} : arrêt propre pendant la pause')
            controle(regler({'commune': 'Disque plein'}) == 200, 'pendant la pause, un réglage s\'enregistre')
            with open(os.path.join(dossier, 'journal-etats.jsonl'), encoding='utf-8') as f:
                controle('Disque plein' in f.read(), 'pendant la pause, le journal s\'écrit')
            # Un autre programme prend tout le reste : un jour s'efface toujours depuis la page.
            ancien = os.path.join(dossier, 'e', 'brut0', '20260101')
            os.makedirs(ancien)
            with open(os.path.join(ancien, '00.rtcm3'), 'wb') as f:
                f.write(b'\0' * 4096)
            if compte:
                for x in (ancien, os.path.join(ancien, '00.rtcm3')):
                    os.chown(x, compte, compte)
            lester('comble', 0)
            controle(regler({'pipeline': 'base', 'index': 1, 'path': '20260101'}, '/api/records/delete') == 200 and not os.path.exists(ancien),
                     'disque à 0 octet : un jour s\'efface depuis la page')
            station.send_signal(signal.SIGKILL)
            station.wait(15)
            avant = octets()
            suivi.oublier()
            station = lancer()
            controle(bool(attendre(lambda: suivi.vu, 40)), 'redémarrage disque plein : diffusion')
            controle(bool(attendre(en_pause, 30)) and lire('/api/vigie/settings')['commune'] == 'Disque plein',
                     'redémarrage disque plein : réglages gardés, enregistrements en pause')
            time.sleep(12)
            silence = suivi.relever()[1]
            controle(octets() == avant and silence < 3, f'redémarrage disque plein : rien de plus n\'est enregistré, diffusion sans trou ({silence:.1f} s)')
            os.unlink(os.path.join(dossier, 'comble'))
            time.sleep(12)
            suivi.relever()
            os.unlink(os.path.join(dossier, 'place'))
            avant = octets()
            controle(bool(attendre(lambda: en_marche() and octets() > avant, 40)), 'place revenue : les enregistrements reprennent seuls')
            lester('suite', reserve + MO)
            controle(bool(attendre(en_pause, 150)), 'disque rempli de nouveau : en pause')
            bas, silence = suivi.relever()
            controle(bas >= reserve - marge and silence < 3, f'réserve gardée, diffusion sans trou ({bas}, {silence:.1f} s)')
            station.send_signal(signal.SIGTERM)
            controle(station.wait(60) == 0, 'arrêt propre pendant la pause')

        if o.partie != 'place':
            # ---- Second disque : « externe », monté sur « usb ».
            for nom in ('machine', 'suite'):
                if os.path.exists(os.path.join(dossier, nom)):
                    os.unlink(os.path.join(dossier, nom))
            externe, usb = os.path.join(dossier, 'externe'), os.path.join(dossier, 'usb')
            os.mkdir(externe)
            os.mkdir(usb)
            subprocess.run(['mount', '-t', 'tmpfs', '-o', f'size={DISQUE}', 'tmpfs', externe], check=True)

            def brancher():
                subprocess.run(['mount', '--bind', externe, usb], check=True)

            def debrancher():
                subprocess.run(['umount', '-l', usb], check=True)
            brancher()
            configurer(8, 4, 'usb/e')
            for x in (externe, usb) if compte else ():
                os.chown(x, compte, compte)
            suivi.oublier()
            station = lancer()
            controle(bool(attendre(lambda: suivi.vu and en_marche() and octets('externe') > 20 * 1000, 60)), 'second disque : enregistrements en marche')
            time.sleep(12)
            suivi.relever()
            debrancher()
            controle(bool(attendre(lambda: en_pause(ABSENT), 30)), 'second disque démonté : RTCM brut et RINEX en pause, motif clair')
            time.sleep(15)
            controle(not os.listdir(usb), f'rien n\'est écrit à sa place sur la carte ({octets("usb")} octets)')
            controle(suivi.relever()[1] < 3, 'second disque démonté : diffusion sans trou')
            place = (lire('/api/vigie').get('place') or {})
            controle(place.get('etat') == 'absent' and '/usb/e/' in (place.get('disque_absent') or ''), 'la page nomme le dossier dont le disque manque')
            station.send_signal(signal.SIGKILL)
            station.wait(15)
            suivi.oublier()
            station = lancer()
            controle(bool(attendre(lambda: suivi.vu and en_pause(ABSENT), 40)), 'redémarrage sans le second disque : diffusion, enregistrements en pause')
            time.sleep(15)
            controle(not os.listdir(usb), 'redémarrage sans lui : toujours rien à sa place')
            avant = octets('externe')
            brancher()
            controle(bool(attendre(lambda: en_marche() and octets('externe') > avant, 40)), 'second disque revenu : les enregistrements reprennent seuls')
            debrancher()
            controle(bool(attendre(lambda: en_pause(ABSENT), 30)), 'démonté de nouveau : en pause')
            controle(regler({'confirm': True}, '/api/vigie/place/carte') == 200 and bool(attendre(lambda: en_marche() and octets('usb') > 0, 40)),
                     'accord donné : enregistrement sur la carte')
            station.send_signal(signal.SIGTERM)
            controle(station.wait(60) == 0, 'arrêt propre')
        suivi.fini = True
        suivi.join(5)
    finally:
        for p in procs:
            if p.poll() is None:
                p.terminate()
        for p in procs:
            try:
                p.wait(15)
            except subprocess.TimeoutExpired:
                p.kill()
        if ecarts or sys.exc_info()[0]:
            journal.seek(0)
            print(b''.join(journal.readlines()[-30:]).decode('utf-8', 'replace'))
        for m in ('usb', 'externe', ''):
            if os.path.ismount(os.path.join(dossier, m)):
                subprocess.run(['umount', '-l', os.path.join(dossier, m)], check=False)
        os.rmdir(dossier)
        if o.ext4:
            os.unlink(image)
            shutil.rmtree(programmes)
    print(f'réserve du disque : {len(ecarts)} écart(s)')
    return 1 if ecarts else 0


if __name__ == '__main__':
    sys.exit(main())
