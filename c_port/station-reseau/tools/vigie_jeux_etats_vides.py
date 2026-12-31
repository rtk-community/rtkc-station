#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Jeux des mesures qui manquaient (finitions de la Station, 17/12/2026) :

1. États sans donnée des pages Enregistrements et Flux (maquettes enregistrements-etats-vides.html et
   flux-etats-vides.html, catalogues des trois états « vide », « désactivé », « inconnu » de chaque
   bloc). La Station n'a pas de page catalogue pour ces deux groupes : chaque bloc est mesuré dans la
   vraie page, mise dans l'état voulu par les réponses de l'API (champ « statuts » pour une réponse en
   erreur), et apparié à son état dans le catalogue (champ « cibles » de l'outil). Un jeu par page et
   par état : enregistrements-etats-vides-<état>.json, flux-etats-vides-<page>-<état>.json.
2. Trois fenêtres du groupe Système, ouvertes par l'adresse de la page :
   fenetres/systeme-sauvegarde-creer.json (systeme-sauvegardes.html#creer),
   fenetres/systeme-place-confirmer.json et fenetres/systeme-place-echec.json (systeme-disques.html#place,
   aperçu de POST /api/records/purge réussi ou en erreur).
4. États sans donnée des pages Système (maquette systeme-etats-vides.html, six blocs) : la page catalogue
   de la Station (systeme-etats-vides.json ; pas de jeu en mode simple : tout est pro d'origine), puis chaque état qui existe en vrai, mesuré dans
   sa page et apparié à sa carte du catalogue (« cibles ») : systeme-etats-vides-<page>-<état>.json.
   Pas de jeu pour un état qui n'existe pas sur la Station (aucun « désactivé » ; Le boîtier et
   Composants jamais vides) : le catalogue le dit, avec la raison.
3. Trois fenêtres du groupe Système ouvertes après un clic (champ « actions » de l'outil, amendement du
   17/12) : fenetres/systeme-sauvegarde-creee.json et fenetres/systeme-sauvegarde-echec.json (clic sur
   « Créer la sauvegarde », réponse 201 ou 507 de POST /api/vigie/sauvegarde, au format de la Station),
   fenetres/systeme-place-faite.json (clic sur « Supprimer » de l'aperçu ; même réponse de
   POST /api/records/purge pour l'aperçu et la suppression, tous les jours supprimés sans erreur).

Les réponses partent des jeux de chaque page (mêmes valeurs que leur maquette) ; adresses locales
seulement (127.0.0.1), aucun nom de domaine, même fictif. Les textes ne comptent pas dans la mesure
(protocole, C1).

Usage : python3 tools/vigie_jeux_etats_vides.py   (récrit ces jeux)."""
import copy
import json
import re
from pathlib import Path

ICI = Path(__file__).resolve().parent.parent / 'tests' / 'vigie'
NOMS = {'North roof': 'Toit nord', 'South mast': 'Mât sud', 'Test bench': "Banc d'essai"}
# Adresses et chemins des jeux d'origine ramenés à des valeurs locales et neutres : noms de domaine fictifs
# (hub, caster), dossiers et exécutable de la Station, nom d'édition.
LOCALES = [(re.compile(r'https://hub\.[a-z]+\.example'), 'https://127.0.0.1:8443'),
           (re.compile(r'\b(hub|caster)\.[a-z]+\.example\b'), '127.0.0.1'),
           (re.compile(r'(?<=/var/lib/)[a-z]+'), 'station'),
           (re.compile(r'(?<=/usr/local/bin/)[a-z]+-station'), 'station'),
           (re.compile(r'(?<=/etc/)[a-z]+(?=/)'), 'station')]


def locales(o, cle=None):
    if isinstance(o, str):
        if cle == 'edition_name':
            return 'Station'
        for r, v in LOCALES:
            o = r.sub(v, o)
        return o
    if isinstance(o, list):
        return [locales(x) for x in o]
    if isinstance(o, dict):
        return {k: locales(v, k) for k, v in o.items()}
    return o


def base(nom):
    return locales(json.loads((ICI / f'{nom}.json').read_text())['api'])


def ecrire(nom, d):
    f = ICI / f'{nom}.json'
    f.parent.mkdir(exist_ok=True)
    f.write_text(json.dumps(d, ensure_ascii=False, separators=(',', ':')) + '\n')


def cat(n, k):
    """k-ième état (1 vide, 2 désactivé, 3 inconnu) du n-ième bloc du catalogue de la maquette."""
    return f'main > div.cat:nth-child({2 + 2 * n}) > section.p:nth-child({k})'


# ---- Enregistrements : blocs « Fichiers » (section c8) et « Dépôt de sauvegarde » (section c4).
def enregistrements():
    for k, etat in enumerate(('vide', 'coupe', 'inconnu'), 1):
        api = base('enregistrements')
        statuts = {}
        rec, push = api['/api/records'], api['/api/records/push?limit=500']
        if etat == 'vide':
            # Sorties présentes, aucun fichier encore ; journaux d'envoi pas encore écrits.
            for r in rec['recordings']:
                r['days'] = []
            for p in push['outputs']:
                p['journal'], p['report'] = 'absent', None
        elif etat == 'coupe':
            # Aucune sortie d'enregistrement, aucun envoi vers un dépôt.
            rec['recordings'], push['outputs'] = [], []
        else:
            # Disque des enregistrements et journal des envois illisibles : réponses en erreur.
            api['/api/records'] = {'error': 'disque illisible'}
            api['/api/records/push?limit=500'] = {'error': 'journal illisible'}
            statuts = {'/api/records': 500, '/api/records/push?limit=500': 500}
        d = {'page': 'enregistrements.html', 'maquette': 'enregistrements-etats-vides.html', 'api': api,
             'noms_propres': NOMS, 'ecarts': []}
        if statuts:
            d['statuts'] = statuts
        d['cibles'] = [{'nom': 'Fichiers', 'maquette': cat(1, k), 'page': 'main div.g > section.p.c8'},
                       {'nom': 'Dépôt de sauvegarde', 'maquette': cat(2, k), 'page': 'main div.g > section.p.c4'}]
        ecrire(f'enregistrements-etats-vides-{etat}', d)


# ---- Flux : neuf blocs du catalogue, sur quatre pages (premier groupe de cartes, main > div.g:nth-child(2)).
BLOCS = {  # bloc du catalogue (rang) : (page, rang de la carte dans la page, nom)
    1: ('flux', 1, 'Signal moyen'), 2: ('flux', 2, 'Chiffres du moment'), 3: ('flux', 3, 'Messages RTCM observés par récepteur'),
    4: ('flux-qualite', 1, 'Signal par direction'), 5: ('flux-qualite', 2, 'Signal par constellation'),
    6: ('flux-qualite', 3, 'Indicateurs de qualité'), 7: ('flux-dispo', 4, '30 derniers jours'), 8: ('flux-dispo', 5, 'Coupures'),
    9: ('flux-detail', 1, 'Détail par récepteur')}
ETATS = {'vide': 1, 'coupe': 2, 'inconnu': 3}


def cibles_flux(page, etat, blocs=None):
    out = []
    for n, (pg, rang, nom) in BLOCS.items():
        if pg != page or (blocs is not None and n not in blocs):
            continue
        # États « désactivé » qui n'existent pas dans la Station : « Chiffres du moment » (la maquette dit
        # « Ne peut pas être désactivé ») ; « Indicateurs de qualité » et « Détail par récepteur » (calculés
        # en mémoire pour chaque récepteur, /api/flux/report et /api/flux/history, sans réglage qui les
        # coupe : le réglage « historiques » ne les touche pas). Les messages RTCM observés sont
        # comptés même sans sortie de diffusion. Pas de cible.
        if n in (2, 3, 6, 9) and etat == 'coupe':
            continue
        out.append({'nom': nom, 'maquette': cat(n, ETATS[etat]), 'page': f'main > div.g:nth-child(2) > section.p:nth-child({rang})'})
    return out


HIST = '/api/flux/history?minutes=60&points=240'


def neuve(api):
    """Récepteurs déclarés, rien encore reçu : champs relevés sur une vraie Station C neuve dont le
    récepteur n'envoie rien (aucune trame, aucun satellite, aucun message, relevés vides)."""
    for p in api['/api/status']['pipelines']:
        for i in p['inputs']:
            i.update(frames=0, last_frame_ms=None, crc_errors=0)
        for o in p['outputs']:
            o.update(frames_sent=0, bytes_sent=0, clients=0)
        p.update(frames_out=0, sky=[], types={}, autonomous_position=None)
        p['obs'] = dict(p.get('obs') or {}, satellites={}, bands={}, latency_ms=None)
    if HIST in api:
        for c in api[HIST]['chains']:
            c.update(t=[], in_bps=[], latency_ms=[], cn0={}, sats={}, types={})


def flux_api(page, etat):
    api, statuts = base(page), {}
    pipes = api['/api/status']['pipelines']
    if page == 'flux':
        j = api['/api/vigie/24h']
        if etat == 'vide':
            j['points'] = []
            neuve(api)
        elif etat == 'coupe':
            api['/api/vigie/24h'] = {'enabled': False, 'points': []}
            for p in pipes:
                p['types'] = {}
                p['outputs'] = [o for o in p['outputs'] if o['kind'] in ('file', 'rinex')]
        else:
            # Force du signal non donnée par les récepteurs ; compteur des messages illisible.
            for x in j['points']:
                x['cn0'] = None
            api[HIST] = {'error': 'compteur illisible'}
            statuts = {HIST: 500}
    elif page == 'flux-qualite':
        sky, cons, rep = '/api/flux/skymap?chain=toit&hours=24', '/api/flux/constellations?chain=toit&hours=24', '/api/flux/report?hours=24'
        if etat == 'vide':
            for c in api[sky]['chains']:
                c['cells'] = []
            api[cons]['points'] = []
            for c in api[rep]['chains']:
                c.pop('signal', None)
        elif etat == 'coupe':
            # Historiques coupés : carte et courbes désactivées ; les indicateurs (en mémoire) restent.
            api[sky] = {'enabled': False}
            api[cons] = {'enabled': False}
        else:
            api[sky], api[cons] = {'error': 'historique illisible'}, {'error': 'historique illisible'}
            api[rep] = {'error': 'historique illisible'}
            statuts = {sky: 500, cons: 500, rep: 500}
    elif page == 'flux-dispo':
        ds, cp = '/api/flux/disponibilite?days=30', '/api/flux/coupures?days=30'
        if etat == 'vide':
            for c in api[ds]['chains']:
                c['days'] = []
            api[cp]['outages'] = []
        elif etat == 'coupe':
            api[ds], api[cp] = {'enabled': False}, {'enabled': False}
        else:
            api[ds], api[cp] = {'error': 'historique illisible'}, {'error': 'historique illisible'}
            statuts = {ds: 500, cp: 500}
    else:  # flux-detail : récepteurs sans aucune mesure (« vide »), aucun récepteur (« inconnu »).
        if etat == 'vide':
            neuve(api)
        elif etat == 'inconnu':
            api['/api/status']['pipelines'] = []
            api['/api/vigie']['pipelines'] = []
    return api, statuts


def flux():
    for page in ('flux', 'flux-qualite', 'flux-dispo', 'flux-detail'):
        for etat in ETATS:
            nom = f'flux-etats-vides-{page.removeprefix("flux-") if page != "flux" else "flux"}-{etat}'
            if (page, etat) == ('flux-detail', 'coupe'):
                (ICI / f'{nom}.json').unlink(missing_ok=True)  # pas d'état « désactivé » (voir cibles_flux)
                continue
            api, statuts = flux_api(page, etat)
            d = {'page': f'{page}.html', 'maquette': 'flux-etats-vides.html', 'api': api, 'noms_propres': NOMS, 'ecarts': []}
            if statuts:
                d['statuts'] = statuts
            d['cibles'] = cibles_flux(page, etat, {1, 3} if (page, etat) == ('flux', 'inconnu') else None)
            ecrire(nom, d)
    # « Chiffres du moment », état « inconnu » : seulement sans aucun récepteur connu (jeu à part : les
    # autres blocs de la page sont alors « vides »).
    api = base('flux')
    api['/api/status']['pipelines'] = []
    api['/api/vigie']['pipelines'] = []
    ecrire('flux-etats-vides-flux-inconnu-chiffres', {'page': 'flux.html', 'maquette': 'flux-etats-vides.html', 'api': api, 'noms_propres': NOMS,
                                                       'ecarts': [], 'cibles': cibles_flux('flux', 'inconnu', {2})})


# ---- Fenêtres du groupe Système.
# Écarts propres aux fenêtres (gel des jeux, finitions 2, 17/12), comme ceux des fenêtres d'État.
NAV_MAQ = {'selecteur': 'main > nav.maq', 'critere': 'C1',
           'raison': "la maquette montre en tête un menu « Autres états de la maquette » (nav.maq) pour passer d'un état "
                     "à l'autre ; la vraie page n'en a pas : elle arrive dans cet état par le bouton ou par l'adresse",
           'decision': 'protocole, septième amendement (16/12/2026)'}


def focus(sel, quoi):
    return {'selecteur': sel, 'critere': 'C2',
            'raison': f"focus {quoi} de la fenêtre à son ouverture (accessibilité), dessiné par le contour de focus du "
                      "navigateur ; la maquette ne montre pas de focus et sa feuille n'a pas de règle :focus-visible",
            'decision': 'consigne des finitions de la Station (17/12/2026) : garder le focus, écart déclaré'}


FOCUS_BOUTON = focus('div.voile > div.dlg > div.pied > button:nth-child(1)', 'du premier bouton')
FOCUS_CHAMP = focus('div.voile > div.dlg > div.fg > div.fd > input', 'du champ « Pourquoi »')
# Fenêtres ouvertes après un clic de souris : le bouton qui reçoit le focus n'a pas de contour (pas de
# :focus-visible après un clic), aucun écart de focus.
CREER = [{'cliquer': 'div.voile > div.dlg [data-ok]'}]


def fenetres():
    sv = json.loads((ICI / 'systeme-sauvegardes.json').read_text())
    ecrire('fenetres/systeme-sauvegarde-creer', {'page': 'systeme-sauvegardes.html#creer', 'maquette': 'systeme-sauvegarde-creer.html',
                                                 'api': locales(sv['api']), 'noms_propres': sv['noms_propres'],
                                                 'ecarts': sv['ecarts'] + [NAV_MAQ, FOCUS_CHAMP]})
    # Sauvegarde créée : réponse 201 de la Station (nom, taille, heure, motif, place restante, sauvegarde chiffrée
    # non réglée), 48 Ko à 10:31 comme la maquette.
    api_cree = locales(sv['api'])
    api_cree['/api/vigie/sauvegarde'] = {'name': 'station-20261206T103100Z.toml', 'size': 48000, 'at_utc': '2026-12-06T10:31:00Z',
                                         'what': 'sauvegarde depuis la page', 'free_bytes': 21400000000, 'backup': 'not_configured'}
    ecrire('fenetres/systeme-sauvegarde-creee', {'page': 'systeme-sauvegardes.html#creer', 'maquette': 'systeme-sauvegarde-creee.html',
                                                 'api': api_cree, 'statuts': {'/api/vigie/sauvegarde': 201}, 'actions': CREER,
                                                 'noms_propres': sv['noms_propres'], 'ecarts': sv['ecarts'] + [NAV_MAQ]})
    # Sauvegarde en échec : 507 de la Station (disque des réglages plein, rien de modifié), au format de ses erreurs.
    api_ko = locales(sv['api'])
    api_ko['/api/vigie/sauvegarde'] = {'error': "disque des réglages plein : il reste 3 Mo, il en faut au moins 10 ; rien n'a été modifié",
                                       'code': 'backup_no_space', 'retryable': False, 'retry_after_s': None, 'request_id': None}
    ecrire('fenetres/systeme-sauvegarde-echec', {'page': 'systeme-sauvegardes.html#creer', 'maquette': 'systeme-sauvegarde-echec.html',
                                                 'api': api_ko, 'statuts': {'/api/vigie/sauvegarde': 507}, 'actions': CREER,
                                                 'noms_propres': sv['noms_propres'], 'ecarts': sv['ecarts'] + [NAV_MAQ]})
    di = json.loads((ICI / 'systeme-disques.json').read_text())
    api = locales(di['api'])
    # Aperçu de « Faire de la place » (maquette) : 214 fichiers, 3,8 Go ; cinq fichiers gardés, pas encore
    # envoyés (09:00 et 08:00 du Toit nord et du Mât sud, 09:00 du Banc d'essai).
    gardes = [('toit', 'QVNT'), ('mat', 'QVNS'), ('banc', 'QVNE')]
    kept = []
    for cid, mp in gardes:
        noms = [f'{mp}00FRA_R_2026340{h}00_01H_30S_MO.rnx.gz' for h in (('09', '08') if cid != 'banc' else ('09',))]
        kept.append({'pipeline': cid, 'index': 1, 'day': '20261206', 'unsent': noms})
    api_ok = copy.deepcopy(api)
    api_ok['/api/records/purge'] = {'preview': True, 'older_than_days': 30, 'bytes': 3800000000,
                                    'deleted': [{'pipeline': c, 'index': 1, 'day': '20261105', 'files': n, 'bytes': b, 'error': None}
                                                for c, n, b in (('toit', 72, 1300000000), ('mat', 72, 1300000000), ('banc', 70, 1200000000))],
                                    'kept': kept}
    ecrire('fenetres/systeme-place-confirmer', {'page': 'systeme-disques.html#place', 'maquette': 'systeme-place-confirmer.html',
                                                'api': api_ok, 'noms_propres': di['noms_propres'], 'ecarts': di['ecarts'] + [NAV_MAQ, FOCUS_BOUTON]})
    # Place faite : clic sur « Supprimer » de l'aperçu ; la même réponse sert à la suppression (jours supprimés sans
    # erreur, fichiers pas encore envoyés gardés).
    ecrire('fenetres/systeme-place-faite', {'page': 'systeme-disques.html#place', 'maquette': 'systeme-place-faite.html',
                                            'api': api_ok, 'actions': [{'attendre': 'div.voile > div.dlg [data-ok]'}, {'cliquer': 'div.voile > div.dlg [data-ok]'}],
                                            'noms_propres': di['noms_propres'], 'ecarts': di['ecarts'] + [NAV_MAQ]})
    api_ko = copy.deepcopy(api)
    api_ko['/api/records/purge'] = {'error': 'Le disque USB est passé en lecture seule après une erreur.'}
    ecrire('fenetres/systeme-place-echec', {'page': 'systeme-disques.html#place', 'maquette': 'systeme-place-echec.html',
                                            'api': api_ko, 'noms_propres': di['noms_propres'], 'ecarts': di['ecarts'] + [NAV_MAQ, FOCUS_BOUTON],
                                            'statuts': {'/api/records/purge': 500}})


# ---- Système : six blocs du catalogue (systeme-etats-vides.html), sur cinq pages.
# Adresses des jeux d'origine (plages de documentation 192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24)
# ramenées à 127.0.0.x dans ces jeux-ci : aucune adresse extérieure, même fictive.
DOC_IP = re.compile(r'\b(?:192\.0\.2|198\.51\.100|203\.0\.113)\.(\d{1,3})\b')


def sans_ip(o):
    if isinstance(o, str):
        return DOC_IP.sub(lambda m: '127.0.0.' + m.group(1), o)
    if isinstance(o, list):
        return [sans_ip(x) for x in o]
    if isinstance(o, dict):
        return {k: sans_ip(v) for k, v in o.items()}
    return o


def sys_base(nom):
    return sans_ip(base(nom))


# Désactivé du catalogue : « Le boîtier » (bloc 1) et « Sauvegardes des réglages » (bloc 5) n'ont pas le lien
# « Activer dans … » de la maquette.
ECART_SYS_COUPE = {'selecteur': ', '.join(f'{cat(n, 2)} a.va' for n in (1, 5)), 'critere': 'C1',
                   'raison': "états « désactivé » de « Le boîtier » et de « Sauvegardes des réglages » : aucun réglage de la Station ne "
                             "coupe ces blocs (courbes et valeurs du boîtier gardées en mémoire, hors de l'historique de Réglages › "
                             "Données ; une copie des réglages est faite à chaque changement, sauvegarde chiffrée réglée ou non) ; la "
                             "carte le dit (« Ne peut pas être désactivé ») au lieu d'un lien vers un réglage qui n'existe pas",
                   'decision': "D6 (aucun faux réglage), comme les blocs Tests, Matériel et Messages du catalogue Diagnostics ; à trancher "
                               "par le propriétaire s'il veut un réglage pour couper ces blocs"}


def systeme():
    api = sys_base('systeme')
    for nom, cles in (('systeme-maj', ('/api/vigie/maj',)), ('systeme-sauvegardes', ('/api/settings', '/api/backup'))):
        a = sys_base(nom)
        for c in cles:
            api[c] = a[c]
    ecrire('systeme-etats-vides', {'page': 'systeme-etats-vides.html', 'maquette': 'systeme-etats-vides.html', 'api': api,
                                   'noms_propres': NOMS, 'ecarts': [ECART_SYS_COUPE]})
    PAGE = 'main > div.g:nth-child(2) > section.p.'
    jeux = []
    # Machine : Le boîtier et Réseau inconnus (surveillance et bilan illisibles) ; Réseau vide (aucune interface hors lo).
    api = sys_base('systeme')
    api['/api/monitor'] = api['/api/diagnostics'] = {'error': 'lecture impossible'}
    jeux.append(('machine-inconnu', 'systeme', api, {'/api/monitor': 500, '/api/diagnostics': 500},
                 [('Le boîtier', 1, 3, 'c5'), ('Réseau', 2, 3, 'c7')]))
    api = sys_base('systeme')
    net = api['/api/diagnostics']['network']
    net['interfaces'] = [{'name': 'lo', 'addresses': ['127.0.0.1'], 'carrier': True, 'speed_mbps': None, 'state': 'unknown', 'wireless': False, 'wifi_quality': None}]
    net['route_v4'] = {}
    jeux.append(('machine-vide', 'systeme', api, {}, [('Réseau', 2, 1, 'c7')]))
    # Programme : état du programme non donné (/api/system illisible).
    api = sys_base('systeme-programme')
    api['/api/system'] = {'error': 'lecture impossible'}
    jeux.append(('programme-inconnu', 'systeme-programme', api, {'/api/system': 500}, [('Composants', 3, 3, 'c8')]))
    # Mises à jour : aucune installée ; journal illisible.
    api = sys_base('systeme-maj')
    api['/api/vigie/maj']['entries'] = []
    jeux.append(('maj-vide', 'systeme-maj', api, {}, [('Historique', 4, 1, 'c12')]))
    api = sys_base('systeme-maj')
    api['/api/vigie/maj'] = {'error': 'journal illisible'}
    jeux.append(('maj-inconnu', 'systeme-maj', api, {'/api/vigie/maj': 500}, [('Historique', 4, 3, 'c12')]))
    # Sauvegardes : aucune copie ni sauvegarde chiffrée ; liste des copies illisible.
    api = sys_base('systeme-sauvegardes')
    api['/api/settings']['copies'], api['/api/settings']['journal'] = [], []
    api['/api/backup'] = {'configured': False, 'running': False, 'keep': None, 'every_h': None, 'report': None}
    jeux.append(('sauvegardes-vide', 'systeme-sauvegardes', api, {}, [('Sauvegardes des réglages', 5, 1, 'c8')]))
    api = sys_base('systeme-sauvegardes')
    api['/api/settings'] = {'error': 'lecture impossible'}
    jeux.append(('sauvegardes-inconnu', 'systeme-sauvegardes', api, {'/api/settings': 500}, [('Sauvegardes des réglages', 5, 3, 'c8')]))
    # Disques : inventaire fait, aucun disque ; inventaire absent.
    api = sys_base('systeme-disques')
    api['/api/system']['storage']['disks'] = []
    jeux.append(('disques-vide', 'systeme-disques', api, {}, [('Disques', 6, 1, 'c7')]))
    api = sys_base('systeme-disques')
    api['/api/system']['storage'] = {'available': False}
    jeux.append(('disques-inconnu', 'systeme-disques', api, {}, [('Disques', 6, 3, 'c7')]))
    for nom, page, api, statuts, cibles in jeux:
        d = {'page': f'{page}.html', 'maquette': 'systeme-etats-vides.html', 'api': api, 'noms_propres': NOMS, 'ecarts': []}
        if statuts:
            d['statuts'] = statuts
        d['cibles'] = [{'nom': n, 'maquette': cat(b, k), 'page': PAGE + c} for n, b, k, c in cibles]
        ecrire(f'systeme-etats-vides-{nom}', d)


if __name__ == '__main__':
    enregistrements()
    flux()
    fenetres()
    systeme()
