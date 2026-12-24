#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Jeux de comparaison des pages « État » de la Station (tests/vigie/etat-*.json) : réponses de l'API
de la Station qui donnent les valeurs des maquettes (docs/maquettes/station-accueil/vigie/,
generateur/subpages.py, complements.py, etats.py : mêmes satellites, mêmes récepteurs, mêmes sorties,
mêmes rovers, même journal), pour le banc scripts/vigie-comparer.cjs (protocole, septième amendement).
Rien de ces jeux n'est servi par la Station : ils remplacent la Station pendant la mesure seulement.

Les données de base (récepteurs, ciel, courbes) sont celles des jeux de l'Accueil
(tools/vigie_jeux_accueil.py) ; ce script y ajoute les routes des pages « État ».

Usage : python3 tools/vigie_jeux_etat.py   (récrit les jeux etat-*.json, avec leurs écarts : ECARTS)."""
import json
import random
import sys
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from vigie_jeux_accueil import HEURE, MAINTENANT, jeu, texte_signal  # noqa: E402

ICI = Path(__file__).resolve().parent.parent / 'tests' / 'vigie'


def utc(j, h, m):
    return datetime(2026, 12, j, h, m, tzinfo=timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def ms(a, mo, j, h=0, m=0):
    return int(datetime(a, mo, j, h, m, tzinfo=timezone.utc).timestamp() * 1000)


# Force du signal de la maquette « Ciel et signal » (titres des barres) ; sous 28 dB-Hz, le satellite est
# « vu mais pas utilisé » : la Station ne donne alors aucun signal mesuré (comme les jeux de l'Accueil).
CN0 = {"G05": 48, "G07": 44, "G09": 29, "G13": 46, "G14": 36, "G17": 49, "G19": 42, "G20": 47, "G27": 18, "G30": 36,
       "E02": 48, "E07": 41, "E08": 36, "E11": 37, "E12": 43, "E24": 37, "E25": 36, "E36": 49,
       "R03": 45, "R04": 30, "R10": 44, "R11": 37, "R12": 20, "R20": 45, "R21": 41,
       "C19": 34, "C20": 39, "C23": 45, "C28": 26, "C29": 47, "C30": 44, "C33": 17, "C36": 26, "C37": 42, "C46": 40}


def etat(relance=None):
    api = jeu('normal')
    # Les maquettes « État » montrent deux alertes en cours (pastilles de la cloche et de l'onglet
    # Diagnostics) : celles du jeu « alerte » de l'Accueil.
    api['/api/agents'] = jeu('alerte')['/api/agents']
    st = api['/api/status']
    for p in st['pipelines']:
        for s in p['sky']:
            cn = CN0.get(s['sat'])
            if cn is not None:
                s['cnr'] = {"1C": float(cn)} if cn >= 28 else {}
    # Sorties de la maquette « Liaisons » : 1 · Toit nord vers le caster de la station (7 rovers) et vers
    # un caster de secours ; 2 · Mât sud vers le caster de la station (3 rovers) ; 3 · Banc d'essai vers
    # un caster extérieur. Les rovers d'un caster extérieur ne sont connus que de lui (page : « — »).
    loc = lambda mp, cl: {"kind": "ntrip_caster", "label": "caster local 0.0.0.0:2101/" + mp, "state": "listening", "clients": cl,
                          "sessions": cl, "bytes_sent": 51234567, "last_error": None}
    ext = lambda h, mp: {"kind": "ntrip", "label": h + ":2101/" + mp, "state": "connected", "clients": 0, "sessions": 0,
                         "bytes_sent": 51234567, "connected_since_ms": MAINTENANT - 25860000, "last_error": None}
    sorties = [[loc("QVNT", 7), ext("127.0.0.2", "QVNT")], [loc("QVNS", 3)], [ext("127.0.0.1", "QVNE")]]
    for k, p in enumerate(st['pipelines']):
        p['outputs'] = sorties[k]
        p['inputs'][0]['last_frame_ms'] = MAINTENANT - 400 - 100 * k
        p['obs'] = {"latency_ms": 8, "satellites": {}, "station_id": 0}
    # Ciel des dernières 24 heures (cases de 10°) : la zone faible du sud-ouest de la maquette.
    cells = [{"az": az, "el": el, "cn0": 31.0 if 190 <= az <= 260 and el < 40 else 44.0, "n": 120}
             for az in range(0, 360, 10) for el in range(0, 90, 10)]
    api['/api/flux/skymap?hours=24'] = {"hours": 24, "enabled": True, "chains": [{"id": p['id'], "cells": cells} for p in st['pipelines']]}
    # Position déclarée de la maquette (ETRF2000, moyenne validée par le hub), vue connecté.
    api['/api/position'] = {"precise": True, "pipelines": [
        {"id": p['id'], "declared": True, "llh": [47.21836412, -0.61294785, 87.412], "ecef": [4338412.227, -46409.881, 4657336.140],
         "frame": "ETRF2000", "origin": "Moyenne de 24 h", "antenna": "SEPCHOKE_B3E6", "antenna_height_m": 1.62,
         "convention": "ARP", "hub": None, "autonomous": None} for p in st['pipelines']]}
    # Écart à la référence (pilier) sur 24 heures, un point par quart d'heure, en mm de la maquette (±15).
    rnd = random.Random(5)
    pts = []
    for j in range(96):
        t = HEURE - (95 - j) * 900000
        for p in st['pipelines']:
            pts.append({"t": t, "chain": p['id'], "src": "pilier", "enu_m": [round(rnd.gauss(0, 4) / 1000, 4), round(rnd.gauss(0, 4) / 1000, 4),
                                                                              round(rnd.gauss(0, 6) / 1000, 4)],
                        "sigma_enu_m": None, "fixed_pct": 100.0, "state": "ok"})
    api['/api/pilier/history'] = {"points": pts, "hours": 24, "step_s": 300, "enabled": True, "chain": None}
    # Historique de la référence : trois références successives (3 déc., 14 sept., 2 mai 2026).
    refs = []
    for p in st['pipelines']:
        for t, o, cur in ((ms(2026, 12, 3, 10), "Moyenne de 24 h", True), (ms(2026, 9, 14, 9), "Moyenne de 24 h", False),
                          (ms(2026, 5, 2, 15), "Saisie à la main", False)):
            refs.append({"t": t, "chain": p['id'], "current": cur, "llh": [47.21836412, -0.61294785, 87.412], "frame": "ETRF2000",
                         "origin": o, "antenna_height_m": 1.62})
    api['/api/vigie/references'] = {"entries": refs}
    # Rovers servis par le caster de la station (identifiant masqué, solution et distance tirées du GGA).
    rov = [("4F2A", "toit", "QVNT", 2.1, "fixed", 4, 3 * 3600 + 12 * 60), ("91C0", "toit", "QVNT", 6.8, "fixed", 4, 3900),
           ("0B77", "mat", "QVNS", 11.4, "float", 5, 540), ("D3E1", "toit", "QVNT", 4.0, "fixed", 4, 5 * 3600 + 40 * 60)]
    api['/api/vigie/rovers'] = {"known": True, "local_casters": 2, "rovers": [
        {"id": i, "chain": c, "mountpoint": mp, "dist_km": d, "solution": s, "quality": q, "since_ms": MAINTENANT - sec * 1000, "gga_age_s": 3}
        for i, c, mp, d, s, q, sec in rov]}
    api['/api/vigie/hub/relance'] = {"links": [relance or {"url": "https://127.0.0.1:8443", "state": "ok", "asked_ms": None, "done": False,
                                                           "ok": False, "at_ms": None, "rtt_ms": None, "revision_before": None,
                                                           "revision": None, "error": None, "next_try_ms": None}]}
    # Demande de nouvelle moyenne (propre au C, document 23) : liaison reliée, aucune demande connue ;
    # le bouton de la maquette est alors actif (vue connectée).
    api['/api/vigie/hub/moyenne'] = {"links": [{"pipeline": st['pipelines'][0]['id'], "url": "https://127.0.0.1:8443", "state": "ok",
                                                "linked": True, "mountpoint": "QVNT", "busy": False, "known": True, "request": None,
                                                "at_ms": MAINTENANT - 4000, "error": None, "error_code": None, "http": None,
                                                "retry_after_s": None}]}
    hubpts = [{"t": HEURE - 300000 * j, "mean_ms": 38.0 + (j % 7), "max_ms": 60, "n": 30, "fail": 0} for j in range(288)]
    api['/api/hub/history'] = {"points": hubpts, "rtt_ms": 38.0, "usual_ms": 40.0, "enabled": True, "hours": 24, "step_s": 300}
    # Journal de la maquette (heures de Paris : 09:31 → 08:31 UTC).
    api['/api/journal/etats'] = {"entries": [
        {"at_utc": utc(6, 8, 31), "subject": "hub", "level": "warn", "title": "Première coupure de la liaison au hub (18 s)."},
        {"at_utc": utc(6, 7, 52), "subject": "Station", "level": "warn", "title": "Signal en baisse au sud-ouest."},
        {"at_utc": utc(6, 5, 0), "subject": "Station", "level": "good", "title": "Bilan quotidien : 24 vérifications, toutes bonnes."},
        {"at_utc": utc(6, 2, 18), "subject": "Station", "level": "good", "title": "Diffusion rétablie d'elle-même après 6 min d'arrêt."},
        {"at_utc": utc(6, 2, 12), "subject": "Station", "level": "crit", "title": "Liaison au caster coupée : Internet absent sur le site."},
        {"at_utc": utc(5, 17, 40), "subject": "hub", "level": "info", "title": "Nouveaux réglages reçus du hub, révision 214."},
        {"at_utc": utc(5, 13, 2), "subject": "Station", "level": "warn", "title": "Fichier RINEX envoyé en retard (quota du dépôt)."},
        {"at_utc": utc(5, 8, 15), "subject": "securite", "level": "info", "title": "Connexion à cette page depuis 192.0.2.20."}]}
    return api


RELANCE_OK = {"url": "https://127.0.0.1:8443", "state": "ok", "asked_ms": MAINTENANT - 4000, "done": True, "ok": True,
              "at_ms": MAINTENANT - 3000, "rtt_ms": 41.0, "revision_before": 214, "revision": 214, "error": None, "next_try_ms": None}
RELANCE_ECHEC = {"url": "https://127.0.0.1:8443", "state": "error", "asked_ms": MAINTENANT - 16000, "done": True, "ok": False,
                 "at_ms": MAINTENANT - 1000, "rtt_ms": None, "revision_before": 214, "revision": None,
                 "error": "délai dépassé (15 s)", "next_try_ms": MAINTENANT + 30000}

# Écarts vrais (C4).
DIALOGUE = ("la maquette montre en tête un menu « Autres états de la maquette » (nav.maq) pour passer d'un état "
            "à l'autre ; la vraie page n'en a pas : elle arrive dans cet état par le bouton ou par l'adresse")
PASTILLE = {"selecteur": "header.top nav.tabs > a > span:nth-child(3)", "critere": "C1",
            "raison": "pastille du nombre d'alertes sur l'onglet « Diagnostics » : elle appartient à l'en-tête commun des pages "
                      "(coquille.js, gabarits.js), que ce groupe de pages ne doit pas changer ; la cloche de l'en-tête montre "
                      "déjà ce nombre ; à faire dans l'en-tête commun, pour toutes les pages à la fois",
            "decision": "consigne du lot « pages de la Station » (16/12/2026) : vigie.css, gabarits.js et coquille.js hors de ce groupe"}
META_ROVERS = {"selecteur": "main div.g > section.p.c5 > div:first-child > span:last-child", "critere": "C2",
               "raison": "« 4 sur 11 affichés » de la maquette : la Station affiche tous les rovers de son caster (« 4 affichés ») ; "
                         "la marge automatique qui aligne ce texte à droite suit sa longueur",
               "decision": "donnée réelle (règle D6 du lot)"}
ECARTS = {}
for p in ('etat-ciel', 'etat-position', 'etat-liaisons', 'etat-journal', 'etat-etats-vides'):
    ECARTS[p] = [PASTILLE]
ECARTS['etat-liaisons'].append(META_ROVERS)
ECARTS['etat-ciel'] += [texte_signal('main section.p.c5 > div:first-child > span:nth-child(3)'),
                        texte_signal('main section.p.c7 > div:nth-child(2) > div > div:nth-child(1) > span:nth-child(4)')]
# Finitions : le premier bouton de chaque fenêtre de relance prend le focus à l'ouverture (accessibilité :
# le clavier part de la fenêtre), avec le contour de focus du navigateur. La maquette, image fixe, ne montre
# aucun focus, et sa feuille (celle de la Station, C5) n'a pas de règle de focus : le contour se voit dans le
# style calculé (C2). Aucun style n'est posé par la page (C1 inchangé).
FOCUS = [{"selecteur": "div.voile > div.dlg > div.pied > button:nth-child(1)", "critere": "C2",
          "raison": "focus du premier bouton de la fenêtre à son ouverture (accessibilité), dessiné par le contour de focus "
                    "du navigateur ; la maquette ne montre pas de focus et sa feuille n'a pas de règle :focus-visible",
          "decision": "consigne des finitions de la Station (17/12/2026) : garder le focus, écart déclaré"}]
for n in ('etat-liaison-relancer', 'etat-liaison-relancee', 'etat-liaison-echec'):
    ECARTS[n] = [PASTILLE, META_ROVERS, {"selecteur": "main > nav.maq", "critere": "C1", "raison": DIALOGUE,
                                         "decision": "protocole, septième amendement (16/12/2026)"}] + FOCUS


def ecrire(nom, page, maquette, api, dossier=ICI):
    j = {"page": page, "maquette": maquette, "api": api,
         "noms_propres": {"North roof": "Toit nord", "South mast": "Mât sud", "Test bench": "Banc d'essai"},
         "ecarts": ECARTS.get(nom, [])}
    dossier.mkdir(parents=True, exist_ok=True)
    (dossier / (nom + '.json')).write_text(json.dumps(j, ensure_ascii=False, separators=(',', ':')) + '\n')


if __name__ == '__main__':
    ICI.mkdir(parents=True, exist_ok=True)
    for p in ('etat-ciel', 'etat-position', 'etat-liaisons', 'etat-journal', 'etat-etats-vides'):
        ecrire(p, p + '.html', p + '.html', etat())
    # Fenêtres de la relance (maquettes etat-liaison-*.html) : écrites à part, dans tests/vigie/fenetres/.
    # L'outil de mesure ne les mesure pas aujourd'hui : il règle l'affichage par le menu « Affichage » de
    # l'en-tête, que le voile d'une fenêtre ouverte recouvre (la maquette contre elle-même échoue aussi).
    # La page les ouvre par l'adresse (#relancer, #resultat) ; l'essai Chromium les vérifie.
    F = ICI / 'fenetres'
    ecrire('etat-liaison-relancer', 'etat-liaisons.html#relancer', 'etat-liaison-relancer.html', etat(), F)
    ecrire('etat-liaison-relancee', 'etat-liaisons.html#resultat', 'etat-liaison-relancee.html', etat(relance=RELANCE_OK), F)
    ecrire('etat-liaison-echec', 'etat-liaisons.html#resultat', 'etat-liaison-echec.html', etat(relance=RELANCE_ECHEC), F)
