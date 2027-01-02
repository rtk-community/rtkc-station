#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""Mesures du seuil « vérifiée par PRIDE » (docs/pride/protocole-seuil.md).

Usage : seuil.py reglage|epreuve  (lancé en administrateur). Les fichiers absents sont
téléchargés ; relancé après une coupure, il garde chaque cas déjà rendu (res.json) et ne le recalcule pas.
"""
import bisect, concurrent.futures, datetime, gzip, hashlib, json, math, os, pathlib, resource, shutil, subprocess, sys, time

RACINE = pathlib.Path('/var/tmp/seuil')
# RNXCMP 4.2.0 (GSI), lit le format compact 3.1 des fichiers RINEX 4
CRX2RNX = '/var/tmp/seuil/outil/crx2rnx'
BRUT, CAS = RACINE / 'brut', RACINE / 'cas'
# réglage : programme de d55eed1b ; épreuve : programme reconstruit depuis 8b8afcd1
STATION = '/var/tmp/seuil/rtkc-station-8b8afcd1'
PRIDE = '/var/tmp/rtkc-pride-essai/opt/pride-pppar'
ATX = pathlib.Path('/var/tmp/pride-jour/brux340/dem/antennes.atx')
JEUX = {
    'reglage': (['BRST00FRA', 'GRAS00FRA', 'ONSA00SWE', 'WTZR00DEU', 'MATE00ITA', 'GOPE00CZE'],
                ['ZIM200CHE', 'BOR100POL', 'MAR600SWE'], [250, 280, 310]),
    'epreuve': (['POTS00DEU', 'HERS00GBR', 'VILL00ESP', 'JOZ200POL', 'MAS100ESP', 'REUN00REU', 'NKLG00GAB',
                 'KOKV00USA'], ['HOFN00ISL', 'FUNC00PRT', 'THTG00PYF'], [200, 230, 330]),
}
CAS_CRITERE = ['24h', '12h', 'trou', 'deplacee', 'radome']
CAS_HORS = ['hauteur', 'antenne']
C_M = 299792458.0
FREQ = {'G': {'1': 1575.42, '2': 1227.60, '5': 1176.45}, 'J': {'1': 1575.42, '2': 1227.60, '5': 1176.45, '6': 1278.75},
        'E': {'1': 1575.42, '5': 1176.45, '6': 1278.75, '7': 1207.14, '8': 1191.795},
        'C': {'1': 1575.42, '2': 1561.098, '5': 1176.45, '6': 1268.52, '7': 1207.14, '8': 1191.795},
        'S': {'1': 1575.42, '5': 1176.45}, 'I': {'5': 1176.45, '9': 2492.028}}


def geodesique(x, y, z):
    a, f = 6378137.0, 1 / 298.257222101
    e2 = f * (2 - f)
    lon = math.atan2(y, x)
    p = math.hypot(x, y)
    lat = math.atan2(z, p * (1 - e2))
    for _ in range(6):
        n = a / math.sqrt(1 - e2 * math.sin(lat) ** 2)
        h = p / math.cos(lat) - n
        lat = math.atan2(z, p * (1 - e2 * n / (n + h)))
    return lat, lon


def enu(ref, d):
    lat, lon = geodesique(*ref)
    sla, cla, slo, clo = math.sin(lat), math.cos(lat), math.sin(lon), math.cos(lon)
    return (-slo * d[0] + clo * d[1], -sla * clo * d[0] - sla * slo * d[1] + cla * d[2],
            cla * clo * d[0] + cla * slo * d[1] + sla * d[2])


def monter(xyz, h):
    lat, lon = geodesique(*xyz)
    return [xyz[0] + h * math.cos(lat) * math.cos(lon), xyz[1] + h * math.cos(lat) * math.sin(lon),
            xyz[2] + h * math.sin(lat)]


def ecart(a, b):
    """(à plat, en hauteur) en millimètres."""
    e, n, u = enu(b, [a[i] - b[i] for i in range(3)])
    return 1000 * math.hypot(e, n), 1000 * u


def lire_gz(p):
    return gzip.decompress(p.read_bytes())


def lire_sp3(p):
    temps, pos = [], []
    for l in p.read_text().split('\n'):
        if l.startswith('*'):
            v = l.split()
            temps.append(int(v[4]) * 3600 + int(v[5]) * 60 + float(v[6]))
            pos.append({})
        elif l.startswith('P') and pos:
            pos[-1][l[1:4]] = (float(l[4:18]) * 1000, float(l[18:32]) * 1000, float(l[32:46]) * 1000)
    return temps, pos


def entete(lignes):
    info = {'types': {}, 'glo': {}}
    sys_courant = None
    for i, l in enumerate(lignes):
        cle = l[60:].strip()
        if cle == 'END OF HEADER':
            info['fin'] = i + 1
            return info
        if cle == 'SYS / # / OBS TYPES':
            if l[0] != ' ':
                sys_courant = l[0]
                info['types'][sys_courant] = []
            info['types'][sys_courant] += l[7:60].split()
        elif cle == 'GLONASS SLOT / FRQ #':
            v = l[4:60]
            for j in range(0, len(v), 7):
                if v[j:j + 3].strip():
                    info['glo'][v[j:j + 3]] = int(v[j + 4:j + 6])
        elif cle == 'ANT # / TYPE':
            info['antenne'] = l[20:36].rstrip()
            info['radome'] = l[36:40].strip() or 'NONE'
        elif cle == 'ANTENNA: DELTA H/E/N':
            info['hen'] = [float(l[0:14]), float(l[14:28]), float(l[28:42])]
        elif cle == 'APPROX POSITION XYZ':
            info['approx'] = [float(l[0:14]), float(l[14:28]), float(l[28:42])]
    raise ValueError('en-tête sans fin')


def blocs(lignes, debut):
    """(secondes du jour, [lignes du bloc]) pour chaque époque."""
    i = debut
    while i < len(lignes):
        l = lignes[i]
        if not l.startswith('>'):
            i += 1
            continue
        v = l[2:].split()
        t = int(v[3]) * 3600 + int(v[4]) * 60 + float(v[5])
        n = int(l[32:35])
        yield t, lignes[i:i + 1 + n]
        i += 1 + n


def deplacer(bloc, t, info, sp3, approx, dh):
    """Antenne plus haute de `dh` mètres : distance raccourcie de dh·sin(élévation)."""
    temps, pos = sp3
    k = max(0, min(bisect.bisect_right(temps, t) - 1, len(temps) - 2))
    w = (t - temps[k]) / (temps[k + 1] - temps[k])
    sortie = [bloc[0]]
    for l in bloc[1:]:
        sat = l[0:3].replace(' ', '0')
        a, b = pos[k].get(sat), pos[k + 1].get(sat)
        if a is None or b is None or sat[0] not in info['types']:
            sortie.append(l)
            continue
        s = [a[i] + w * (b[i] - a[i]) for i in range(3)]
        los = [s[i] - approx[i] for i in range(3)]
        sin_el = enu(approx, los)[2] / math.hypot(*los)
        d = -dh * sin_el
        champs = list(l)
        for j, code in enumerate(info['types'][sat[0]]):
            debut = 3 + 16 * j
            brut = l[debut:debut + 14]
            if code[0] not in 'CL' or not brut.strip():
                continue
            v = float(brut)
            if code[0] == 'C':
                v += d
            else:
                bande = code[1]
                if sat[0] == 'R':
                    k_glo = info['glo'].get(sat)
                    f = {'1': None if k_glo is None else 1602 + k_glo * 0.5625,
                         '2': None if k_glo is None else 1246 + k_glo * 0.4375,
                         '3': 1202.025, '4': 1600.995, '6': 1248.06}.get(bande)
                else:
                    f = FREQ[sat[0]].get(bande)
                if f is None:
                    champs[debut:debut + 14] = ' ' * 14
                    continue
                v += d * f * 1e6 / C_M
            champs[debut:debut + 14] = f'{v:14.3f}'
        sortie.append(''.join(champs))
    return sortie


def preparer_station(nom, jour, retouches):
    """Fichier RINEX prêt, en-tête lu ; None si la station ne convient pas."""
    src = BRUT / f'{nom}_{jour}.crx.gz'
    if not src.exists():
        url = f'https://igs.bkg.bund.de/root_ftp/IGS/obs/2026/{jour}/{nom}_R_2026{jour}0000_01D_30S_MO.crx.gz'
        if subprocess.run(['curl', '-sS', '-L', '-m', '600', '-f', '-o', str(src), url]).returncode:
            return None
    d = subprocess.run([CRX2RNX, '-'], input=gzip.decompress(src.read_bytes()), capture_output=True)
    if d.returncode:
        retouches.append(f'{nom} {jour} : format compact illisible, station remplacée')
        return None
    texte = d.stdout.decode('latin-1').split('\n')
    if texte[0].lstrip().startswith('4.'):
        texte[0] = '     3.04' + texte[0][9:]
        retouches.append(f'{nom} {jour} : en-tête RINEX 4 réétiqueté 3.04')
    info = entete(texte)
    h, e, n = info['hen']
    if e or n:
        if max(abs(e), abs(n)) > 0.002:
            retouches.append(f'{nom} {jour} : excentricité horizontale {e} {n} m, station remplacée')
            return None
        i = next(i for i, l in enumerate(texte) if l[60:].strip() == 'ANTENNA: DELTA H/E/N')
        texte[i] = f'{h:14.4f}{0:14.4f}{0:14.4f}' + texte[i][42:]
        retouches.append(f'{nom} {jour} : excentricité horizontale {e} {n} m mise à zéro')
    return texte, info


def calibree(antenne, radome):
    cle = f'{antenne:<16}{radome:<4}'
    return any(l.startswith(cle) and l[60:].startswith('TYPE / SERIAL NO') for l in ATX.read_text().split('\n'))


def verite(jour, code):
    xyz = {}
    for l in lire_gz(BRUT / f'COD0OPSFIN_2026{jour}0000_01D_01D_SOL.SNX.gz').decode('latin-1').split('\n'):
        v = l.split()
        if len(v) > 8 and v[1] in ('STAX', 'STAY', 'STAZ') and v[2] == code and l.startswith(' '):
            xyz[v[1]] = float(v[8])
        if l.startswith('-SOLUTION/ESTIMATE'):
            break
    return [xyz[k] for k in ('STAX', 'STAY', 'STAZ')] if len(xyz) == 3 else None


def produits(jour):
    d = RACINE / f'produits{jour}'
    d.mkdir(exist_ok=True)
    noms = {'orbites.sp3': '05M_ORB.SP3', 'horloges.clk': '30S_CLK.CLK', 'biais.bia': '01D_OSB.BIA',
            'rotation.erp': '01D_ERP.ERP'}
    for cible, f in noms.items():
        if not (d / cible).exists():
            (d / cible).write_bytes(lire_gz(BRUT / f'COD0OPSFIN_2026{jour}0000_01D_{f}.gz'))
    if not (d / 'ephemerides.rnx').exists():
        (d / 'ephemerides.rnx').write_bytes(lire_gz(BRUT / f'brdc{jour}.rnx.gz'))
    shutil.copy(ATX, d / 'antennes.atx')
    return d


def telecharger(jours, stations):
    base = 'https://igs.bkg.bund.de/root_ftp/IGS'
    code = 'https://www.aiub.unibe.ch/download/CODE/2026'
    voulus = []
    for j in jours:
        for f in ('05M_ORB.SP3', '30S_CLK.CLK', '01D_OSB.BIA', '01D_ERP.ERP', '01D_SOL.SNX'):
            n = f'COD0OPSFIN_2026{j}0000_01D_{f}.gz'
            voulus.append((n, f'{code}/{n}'))
        voulus.append((f'brdc{j}.rnx.gz', f'{base}/BRDC/2026/{j}/BRDC00IGS_R_2026{j}0000_01D_MN.rnx.gz'))
    for nom, url in voulus:
        if not (BRUT / nom).exists():
            if subprocess.run(['curl', '-sS', '-L', '-m', '900', '-f', '-o', str(BRUT / (nom + '.part')), url]).returncode:
                raise SystemExit(f'téléchargement impossible : {url}')
            (BRUT / (nom + '.part')).rename(BRUT / nom)


def lancer(commande, sortie):
    """Programme lancé seul : durée, mémoire maximale, sortie."""
    code = ('import json,resource,subprocess,sys,time\n'
            't=time.time();r=subprocess.run(sys.argv[2:],stdout=open(sys.argv[1],"w"),stderr=subprocess.STDOUT,'
            'timeout=7200)\n'
            'u=resource.getrusage(resource.RUSAGE_CHILDREN)\n'
            'print(json.dumps([r.returncode,round(time.time()-t,1),round(u.ru_maxrss/1024)]))\n')
    p = subprocess.run([sys.executable, '-I', '-c', code, str(sortie), *commande], capture_output=True, text=True)
    return json.loads(p.stdout) if p.returncode == 0 else [None, None, None]


def un_cas(job):
    jeu, nom, jour, cas, lignes, info, vrai_arp = job
    d = CAS / jeu / f'{nom[:4]}-{jour}-{cas}'
    res = {'station': nom[:4], 'jour': jour, 'cas': cas}
    if (d / 'res.json').exists():
        return json.loads((d / 'res.json').read_text())
    shutil.rmtree(d, ignore_errors=True)
    for s in ('notre', 'dem', 'out'):
        (d / s).mkdir(parents=True)
    prod = produits_prets[jour]
    antenne, radome, h = info['antenne'], info['radome'], info['hen'][0]
    fin = info['fin']
    tete = lignes[:fin]
    if cas in ('12h', 'trou', 'deplacee'):
        sp3 = sp3_prets[jour]
        corps = []
        for t, bloc in blocs(lignes, fin):
            if cas == '12h' and t >= 43200:
                continue
            if cas == 'trou' and 32400 <= t < 54000:
                continue
            if cas == 'deplacee' and t >= 43200:
                bloc = deplacer(bloc, t, info, sp3, info['approx'], 0.03)
            corps += bloc
        texte = tete + corps
    else:
        texte = list(lignes)
    if cas == 'radome':
        radome = 'NONE'
    if cas == 'hauteur':
        h += 0.10
    if cas == 'antenne':
        antenne = 'TRM59800.00' if antenne != 'TRM59800.00' else 'LEIAR25.R4'
        radome = 'NONE'
    if cas in ('radome', 'hauteur', 'antenne'):
        for i in range(fin):
            etiquette = texte[i][60:].strip()
            if etiquette == 'ANT # / TYPE':
                texte[i] = texte[i][:20] + f'{antenne:<16}{radome:<4}' + texte[i][40:]
            elif etiquette == 'ANTENNA: DELTA H/E/N':
                texte[i] = f'{h:14.4f}' + texte[i][14:]
    mesures = ('\n'.join(texte).rstrip('\n') + '\n').encode('latin-1')
    for dossier in (d / 'notre', d / 'dem'):
        (dossier / 'mesures.rnx').write_bytes(mesures)
        for f in ('orbites.sp3', 'horloges.clk', 'biais.bia', 'antennes.atx'):
            os.link(prod / f, dossier / f)
    for f in ('ephemerides.rnx', 'rotation.erp'):
        os.link(prod / f, d / 'dem' / f)
    date = (datetime.date(2026, 1, 1) + datetime.timedelta(jour - 1)).isoformat()
    ident = f'{nom[:4].lower()}{jour}{cas}'
    (d / 'notre/demande.json').write_text(json.dumps({
        'format': 1, 'id': ident, 'jour': date, 'produits': 'final', 'antenne': antenne, 'radome': radome, 'serie': '',
        'hauteur_m': round(h, 4), 'antenne_confirmee': True, 'voisine': False, 'table_reprise': False,
        'autonome_ecef_m': info['approx'],
        'fichiers': {'mesures': 'mesures.rnx', 'orbites': 'orbites.sp3', 'horloges': 'horloges.clk',
                     'biais': 'biais.bia', 'antennes': 'antennes.atx'}}))
    (d / 'dem/demande.json').write_text(json.dumps({
        'version': 1, 'id': ident, 'jour': date, 'final': True, 'antenne': antenne, 'radome': radome,
        'hauteur_m': round(h, 4), 'gps_utc_s': 18, 'maree': ''}))
    for p in [d, *d.rglob('*')]:
        os.chmod(p, 0o755 if p.is_dir() else 0o644)
    os.chown(d / 'out', 64123, 64123)
    res['notre_prog'] = lancer([STATION, '--calculer-position', str(d / 'notre')], d / 'notre.log')
    res['pride_prog'] = lancer(['unshare', '-n', 'setpriv', '--reuid', '64123', '--regid', '64123', '--clear-groups',
                                STATION, '--second-calcul', 'calculer', str(d / 'dem'), str(d / 'out'), PRIDE],
                               d / 'pride.json')
    try:
        n = json.loads((d / 'notre/resultat.json').read_text())
        res['notre_verdict'] = n.get('verdict')
        res['notre_raisons'] = [r.get('code') if isinstance(r, dict) else r for r in n.get('raisons') or []]
        arp = (n.get('itrf2020') or {}).get('arp')
        res['notre_arp'] = arp
    except (OSError, ValueError):
        res['notre_verdict'], arp = 'absent', None
    try:
        t = (d / 'pride.json').read_text()
        p = json.loads(t[t.index('{'):])
        res['pride_code'] = p.get('code')
        parp = monter(p['ecef_m'], p['hauteur_m']) if p.get('code') == 'ok' else None
    except (OSError, ValueError, KeyError):
        res['pride_code'], parp = 'absent', None
    res['pride_arp'] = parp
    if arp:
        res['notre_verite_mm'] = ecart(arp, vrai_arp)
    if parp:
        res['pride_verite_mm'] = ecart(parp, vrai_arp)
    if arp and parp:
        res['notre_pride_mm'] = ecart(arp, parp)
    for f in ('notre/mesures.rnx', 'dem/mesures.rnx'):
        (d / f).unlink()
    shutil.rmtree(d / 'out', ignore_errors=True)
    for p in (d / 'notre').iterdir():
        if p.is_dir():
            shutil.rmtree(p, ignore_errors=True)
    (d / 'res.json').write_text(json.dumps(res))
    return res


produits_prets, sp3_prets = {}, {}


def main():
    jeu = sys.argv[1]
    stations, reserve, jours = JEUX[jeu]
    retouches, jobs, remplacees = [], [], []
    telecharger(jours, stations)
    for jour in jours:
        produits_prets[jour] = produits(jour)
        sp3_prets[jour] = lire_sp3(produits_prets[jour] / 'orbites.sp3')
    attente = list(reserve)
    for nom in stations:
        while True:
            prets = {}
            for jour in jours:
                p = preparer_station(nom, jour, retouches)
                if p is None:
                    break
                lignes, info = p
                v = verite(jour, nom[:4])
                if v is None or not calibree(info['antenne'], info['radome']):
                    retouches.append(f'{nom} {jour} : ' + ('absente de la solution de CODE' if v is None
                                     else f"antenne {info['antenne']} {info['radome']} absente de la table"))
                    break
                prets[jour] = (lignes, info, monter(v, info['hen'][0]))
            if len(prets) == len(jours):
                break
            if not attente:
                raise SystemExit(f'plus de réserve pour {nom}')
            remplacees.append((nom, attente[0]))
            nom = attente.pop(0)
        for jour, (lignes, info, vrai) in prets.items():
            for cas in CAS_CRITERE + CAS_HORS:
                if cas == 'radome' and info['radome'] == 'NONE':
                    continue
                jobs.append((jeu, nom, jour, cas, lignes, info, vrai))
    print(f'{len(jobs)} cas ; remplacées : {remplacees}', flush=True)
    for r in retouches:
        print(r)
    resultats = []
    import multiprocessing
    with concurrent.futures.ProcessPoolExecutor(3, mp_context=multiprocessing.get_context("fork")) as pool:
        for r in pool.map(un_cas, jobs):
            resultats.append(r)
            print(r['station'], r['jour'], r['cas'], r.get('notre_verdict'), r.get('pride_code'),
                  [round(x, 1) for x in r.get('notre_pride_mm', [])], flush=True)
    (RACINE / f'{jeu}.json').write_text(json.dumps({'retouches': retouches, 'remplacees': remplacees,
                                                     'resultats': resultats}, indent=1))
    sommes = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(BRUT.iterdir())}
    (RACINE / f'{jeu}-sommes.json').write_text(json.dumps(sommes, indent=1))


if __name__ == '__main__':
    main()
