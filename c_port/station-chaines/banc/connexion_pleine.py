#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Station C sans matériel, dans un espace réseau et de montage privé."""
import datetime
import errno
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parent))
from place import HOTE, MO, SANS_PROXY, attendre, port


def exiger(valide, quoi):
    if not valide:
        raise RuntimeError(quoi)
    print('ok   ', quoi, flush=True)


def jouer(d, binaire):
    api = port()
    base = f'http://{HOTE}:{api}'
    conf = d/'station.toml'
    conf.write_text(f"""[station]
name="Essai"
[api]
listen="{HOTE}:{api}"
[[pipeline]]
id="base"
[[pipeline.input]]
kind="tcp"
address="{HOTE}:{port()}"
[[pipeline.output]]
kind="file"
dir="rtcm"
keep_days=90
""")
    conf.chmod(0o600)
    jour = (datetime.datetime.now(datetime.timezone.utc)-datetime.timedelta(days=9)).strftime('%Y%m%d')
    ancien = d/'rtcm'/jour/'00.rtcm3'
    ancien.parent.mkdir(parents=True)
    ancien.write_bytes(bytes(12*MO))
    (d/'vigie.json').write_text('{"commune":"Essai"}\n')
    (d/'controle'/'secrets').mkdir(mode=0o700,parents=True)
    passe = {'password': secrets.token_hex(18)}

    def api_json(route, corps=None, entete=None, codes=(200,)):
        headers = {'Origin': base, 'Content-Type': 'application/json'}
        if entete:
            headers['Cookie'] = entete
        req = urllib.request.Request(base+'/api/'+route, headers=headers,
                                     data=None if corps is None else json.dumps(corps).encode())
        try:
            r = SANS_PROXY.open(req, timeout=15)
        except urllib.error.HTTPError as e:
            r = e
        with r:
            if r.status not in codes:
                raise RuntimeError(f'{route} a répondu {r.status} au lieu de {codes}')
            v = r.read()
            return (json.loads(v) if v and r.status == 200 else {},
                    r.headers.get('Set-Cookie','').split(';')[0])

    def lancer():
        return subprocess.Popen([binaire,'--config',str(conf)], cwd=d, stdout=subprocess.DEVNULL,
                                env=os.environ | {'STATION_LOCAL_NETWORKS':'127.0.0.0/8',
                                                  'ST_HORLOGE_ETAT':'synchro'})

    def pret():
        attendre('Station disponible',lambda: api_json('login'),30)

    def arreter(p):
        p.terminate()
        exiger(p.wait(60)==0,'arrêt propre')

    p = lancer()
    try:
        pret()
        _, initiale = api_json('login/setup',passe)
        api_json('logout',{},initiale)
        # Ne jamais remplir autre chose que le tmpfs borné de cet essai.
        exiger(os.path.ismount(d) and os.statvfs(d).f_blocks*os.statvfs(d).f_frsize == 48*MO,
               'volume temporaire de 48 Mio')
        with (d/'remplissage').open('wb',buffering=0) as f:
            try:
                for _ in range(50):
                    f.write(bytes(MO))
            except OSError as e:
                if e.errno != errno.ENOSPC:
                    raise
        exiger(not os.statvfs(d).f_bavail,'plus aucun bloc libre')
        api_json('login',{'password':'essai incorrect'},codes=(403,))
        etat, ephemere = api_json('login',passe)
        exiger(ephemere and etat.get('session_temporary') and
               api_json('status',entete=ephemere)[0].get('session_temporary'),
               'session temporaire après contrôle du mot de passe')
        subprocess.run([sys.argv[2],str(d/'controle')],check=True)
        api_json('logout',{},ephemere)
        exiger(not api_json('login',entete=ephemere)[0]['has_session'],'déconnexion sur disque plein')
        _, ephemere = api_json('login',passe)
        api_json('vigie/settings',{'commune':'Autre','enregistrements_plein':'effacer'},ephemere,(422,))
        choix = api_json('vigie/settings',{'enregistrements_plein':'effacer'},ephemere)[0]
        exiger(choix['enregistrements_plein']=='effacer' and choix.get('place_temporary')
               and choix['commune']=='Essai','choix seul en mémoire')
        attendre('choix appliqué au collecteur', lambda: api_json('vigie',entete=ephemere)[0]
                 .get('place',{}).get('choix')=='effacer',30)
        if os.environ.get('ST_CAPTURES_PLEIN'):
            subprocess.run(['node','../scripts/test-station-vigie-disque-plein.cjs',base],
                           input=json.dumps(passe),text=True,check=True,timeout=100)
        exiger(ancien.exists(),'jour conservé avant confirmation')
        api_json('records/purge',{'older_than_days':5,'confirm':True},ephemere)
        attendre('jour effacé',lambda: not ancien.exists(),20)
        exiger(os.statvfs(d).f_bavail>0,'place revenue')
        api_json('vigie/settings',{'commune':'Après'},ephemere)
        exiger(api_json('login',entete=ephemere)[0].get('session_temporary'),
               'la session existante reste temporaire')
        normal, durable = api_json('login',passe)
        exiger(not normal.get('session_temporary'),'nouvelle session durable')
        arreter(p)
        p = lancer()
        pret()
        exiger(not api_json('login',entete=ephemere)[0]['has_session'] and
               api_json('login',entete=durable)[0]['has_session'],'seule la session durable revient')
        reglage = api_json('vigie/settings',entete=durable)[0]
        exiger(reglage['enregistrements_plein']=='pause' and reglage['commune']=='Après'
               and not reglage.get('place_temporary'),'aucun effacement temporaire enregistré indirectement')
    finally:
        if p.poll() is None:
            arreter(p)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as dossier:
        subprocess.run(['mount','-t','tmpfs','-o','size=48m,mode=0700','tmpfs',dossier],check=True)
        try:
            jouer(Path(dossier),str(Path(sys.argv[1]).resolve()))
        finally:
            subprocess.run(['umount',dossier],check=True)
