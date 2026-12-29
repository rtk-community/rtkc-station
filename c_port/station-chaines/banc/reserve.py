#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Réserve du disque, avec la vraie Station C et un récepteur simulé, sur un petit disque en mémoire.

    unshare -rnm … python3 -I reserve.py --station <rtkc-station> --faux-recepteur <faux_recepteur>

Le disque porte les réglages, les journaux et les enregistrements, comme la carte d'une petite machine. Des
enregistrements RTCM brut et RINEX le remplissent. La place libre et la diffusion sont suivies sans arrêt :
  - la réserve (un dixième de ce petit disque) n'est jamais entamée par les enregistrements ;
  - la diffusion ne s'arrête et ne ralentit jamais ;
  - pendant la pause, un réglage s'enregistre et le journal des états s'écrit ;
  - la Station redémarre, même tuée, et les enregistrements restent en pause ;
  - la place revient : ils reprennent seuls, dans la réserve toujours intacte.

Code de sortie : 0 si tout est conforme, 1 sinon. Durée : deux minutes environ."""
import argparse
import json
import os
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
DISQUE = 16 * (1 << 20)
A_ELLE = 300 * 1000  # réglages et journaux que la Station écrit elle-même dans la réserve
MOTIF = 'enregistrement en pause : disque presque plein'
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
    o = a.parse_args()
    dossier, procs, ecarts = tempfile.mkdtemp(prefix='reserve-'), [], []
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

    def regler(corps):
        q = urllib.request.Request(f'http://{HOTE}:{api}/api/vigie/settings', json.dumps(corps).encode(),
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

    def en_pause():
        return all(s['state'] == 'error' and s['last_error'] == MOTIF for s in enregistrements())

    def en_marche():
        return all(s['state'] == 'writing' for s in enregistrements())

    def octets():
        return sum(os.path.getsize(os.path.join(r, n)) for r, _, noms in os.walk(os.path.join(dossier, 'e')) for n in noms)

    def lancer():
        p = subprocess.Popen([os.path.abspath(o.station), '--config', chemin], cwd=dossier, stdout=subprocess.DEVNULL,
                             stderr=journal, env=dict(os.environ, ST_HORLOGE_ETAT='synchro'))
        procs.append(p)
        return p
    try:
        chemin = os.path.join(dossier, 'station.toml')
        with open(chemin, 'w', encoding='utf-8') as f:
            f.write(f'[station]\nname = "essai"\n[api]\nlisten = "{HOTE}:{api}"\n[[pipeline]]\nid = "base"\n'
                    f'[[pipeline.input]]\nkind = "tcp"\naddress = "{HOTE}:{entree}"\n'
                    f'[[pipeline.output]]\nkind = "tcp_server"\nlisten = "{HOTE}:{sortie}"\n')
            for k in range(24):  # plusieurs enregistrements : le disque se remplit en une minute
                f.write(f'[[pipeline.output]]\nkind = "file"\ndir = "e/brut{k}"\nkeep_days = 90\n')
            for k in range(4):
                f.write(f'[[pipeline.output]]\nkind = "rinex"\ndir = "e/rinex{k}"\nkeep_days = 90\ninterval_s = 1\n')
        os.chmod(chemin, 0o600)
        v = os.statvfs(dossier)
        reserve = v.f_blocks * v.f_frsize // 10
        # Le reste de la machine : autres fichiers, jusqu'à laisser un peu plus que la réserve.
        with open(os.path.join(dossier, 'machine'), 'wb') as f:
            f.write(b'\0' * (libre(dossier) - reserve - 1200 * 1000))
        with open(os.path.join(dossier, 'place'), 'wb') as f:  # à rendre plus tard
            f.write(b'\0' * (900 * 1000))
        procs.append(subprocess.Popen([os.path.abspath(o.faux_recepteur), 'rtcm', '11', str(entree)],
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        suivi = Suivi(dossier, sortie)
        suivi.start()
        station = lancer()
        controle(bool(attendre(lambda: suivi.recu > 0, 40)), 'diffusion')
        controle(bool(attendre(lambda: octets() > 50 * 1000, 40)), 'enregistrements en marche')
        controle(bool(attendre(en_pause, 60)), 'réserve atteinte : RTCM brut et RINEX en pause, même motif')
        avant = octets()
        time.sleep(20)
        bas, silence = suivi.relever()
        controle(bas >= reserve - A_ELLE, f'réserve jamais entamée par les enregistrements ({bas} libres au plus bas, réserve {reserve})')
        controle(silence < 3, f'diffusion sans trou ({silence:.1f} s au plus)')
        controle(octets() == avant, 'pendant la pause, rien de plus n\'est enregistré')
        controle(regler({'commune': 'Disque plein'}) == 200, 'pendant la pause, un réglage s\'enregistre')
        with open(os.path.join(dossier, 'journal-etats.jsonl'), encoding='utf-8') as f:
            controle('Disque plein' in f.read(), 'pendant la pause, le journal s\'écrit')
        station.send_signal(signal.SIGKILL)
        station.wait(15)
        avant = octets()
        suivi.oublier()
        station = lancer()
        controle(bool(attendre(lambda: suivi.vu, 40)), 'redémarrage disque plein : diffusion')
        controle(bool(attendre(en_pause, 30)) and lire('/api/vigie/settings')['commune'] == 'Disque plein',
                 'redémarrage disque plein : réglages gardés, enregistrements en pause')
        time.sleep(12)
        bas, silence = suivi.relever()
        controle(octets() == avant and bas >= reserve - A_ELLE and silence < 3,
                 f'redémarrage disque plein : rien de plus n\'est enregistré, diffusion sans trou ({bas}, {silence:.1f} s)')
        os.unlink(os.path.join(dossier, 'place'))
        avant = octets()
        controle(bool(attendre(lambda: en_marche() and octets() > avant, 40)), 'place revenue : les enregistrements reprennent seuls')
        controle(bool(attendre(en_pause, 90)), 'disque rempli de nouveau : en pause')
        bas, silence = suivi.relever()
        controle(bas >= reserve - A_ELLE and silence < 3, f'réserve gardée, diffusion sans trou ({bas}, {silence:.1f} s)')
        station.send_signal(signal.SIGTERM)
        controle(station.wait(60) == 0, 'arrêt propre pendant la pause')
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
        subprocess.run(['umount', '-l', dossier], check=False)
        os.rmdir(dossier)
    print(f'réserve du disque : {len(ecarts)} écart(s)')
    return 1 if ecarts else 0


if __name__ == '__main__':
    sys.exit(main())
