#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Jeux de comparaison des pages Flux de la Station (tests/vigie/flux*.json) : réponses de l'API de la
Station qui donnent les valeurs des maquettes flux.html, flux-qualite.html, flux-dispo.html et
flux-detail.html (docs/maquettes/station-accueil/vigie/, generateur/pages.py flux et subpages.py
flux_qualite, flux_dispo, flux_detail : mêmes récepteurs, mêmes courbes, mêmes cases), pour le banc
scripts/vigie-comparer.cjs (protocole, septième amendement). Rien de ces jeux n'est servi par la
Station : ils remplacent la Station pendant la mesure seulement.

Usage : python3 tools/vigie_jeux_flux.py   (récrit les quatre jeux, avec leurs écarts : ECARTS)."""
import json
import math
import random
from datetime import datetime, timezone
from pathlib import Path

ICI = Path(__file__).resolve().parent.parent / 'tests' / 'vigie'
MAINTENANT = int(datetime(2026, 12, 6, 9, 29, 14, tzinfo=timezone.utc).timestamp() * 1000)
HEURE = int(datetime(2026, 12, 6, 9, 29, 0, tzinfo=timezone.utc).timestamp() * 1000)
MINUIT = int(datetime(2026, 12, 5, 23, 0, 0, tzinfo=timezone.utc).timestamp() * 1000)  # minuit à Paris
# Récepteurs de la maquette : id, nom, point de montage, modèle, rovers, satellites vus et utilisés,
# signal moyen, débit envoyé (kb/s), âge (ms), disponibilité 24 h, trames perdues, octets du jour.
RX = [("toit", "Toit nord", "QVNT", "Septentrio mosaic-X5", 7, (35, 30), 41, 5.6, 400, 99.58, 12, 1207000),
      ("mat", "Mât sud", "QVNS", "Unicore UM980", 3, (34, 31), 43, 5.1, 500, 99.58, 9, 1101000),
      ("banc", "Banc d'essai", "QVNE", "Quectel LC29H", 1, (29, 24), 38, 3.3, 600, 99.51, 41, 713000)]
# Messages de la maquette (Hz) ; « None » : non envoyé par ce récepteur.
MSGS = [("1006", 0.1, 0.1, 0.1), ("1033", 0.1, 0.1, 0.1), ("1077", 1, 1, 1), ("1087", 1, 1, None), ("1097", 1, 1, 1),
        ("1127", 1, 1, 1), ("1230", 0.1, 0.1, None)]
SYSTEMES = ["G", "E", "R", "C"]
# Les deux avertissements de la maquette (pastilles « 2 » de la cloche et de l'onglet Diagnostics) :
# ceux de l'état « alerte » de l'accueil (tools/vigie_jeux_accueil.py).
DIAGNOSTICS = [{"level": "warning", "title": "Signal affaibli au sud-ouest", "class": "diag.sky", "since_utc": "2026-12-06T07:52:00Z", "chains": ["toit"],
                "cause": "8 satellites sont passés sous 35 dB-Hz dans la même direction",
                "actions": ["Cause fréquente : un obstacle nouveau devant l'antenne (branche, engin, bâche) ou de l'eau sur l'antenne"]},
               {"level": "warning", "title": "Liaison au hub instable", "class": "diag.internet", "since_utc": "2026-12-06T08:31:00Z", "chains": [],
                "cause": "3 coupures brèves en 1 h", "actions": ["L'envoi vers le caster n'est pas touché, mais le hub ne voit plus la station en continu"]}]


def ciel(vus, utilises, moyen):
    """Satellites de la maquette : `vus` satellites, dont `utilises` avec un signal mesuré, de signal
    moyen `moyen` dB-Hz (meilleur signal de chaque satellite)."""
    out = []
    for i in range(vus):
        s = SYSTEMES[i % 4]
        cnr = {"1C": float(moyen + (i % 3) - 1)} if i < utilises else {}
        out.append({"sat": f"{s}{i + 1:02d}", "sys": s, "az": float(i * 37 % 360), "el": float(10 + i * 7 % 75), "cnr": cnr})
    return out


def status(rxs):
    pipes = []
    for k, (cid, nom, mp, mod, rov, (vus, util), moyen, kbs, age, dispo, perdues, octets) in enumerate(rxs):
        types = {t: {"count": 3600, "last_ms": MAINTENANT - 1000} for t, *hz in MSGS if hz[k] is not None}
        pipes.append({"id": cid, "active_input": 0, "frames_out": 86400, "rewritten": 0, "injected": 0, "filtered": 0, "standby_frames": 0,
                      "inputs": [{"label": "série /dev/ttyACM" + str(k), "state": "receiving", "frames": 86400, "last_frame_ms": MAINTENANT - 1000,
                                  "crc_errors": 0, "last_error": None}],
                      "outputs": [{"kind": "file", "label": "fichiers", "state": "writing", "bytes_sent": 1, "frames_sent": 1, "clients": 0},
                                  {"kind": "ntrip", "label": "127.0.0.1:2101/" + mp, "state": "connected", "clients": rov,
                                   "sessions": rov, "bytes_sent": 51234567, "frames_sent": 86400, "lagged_frames": 0, "last_error": None}],
                      "obs": {"latency_ms": age, "satellites": {}, "position_source": "declared", "station_id": 2417 + k},
                      "sky": ciel(vus, util, moyen), "types": types, "autonomous_position": None})
    return {"name": "Ferme des Quatre-Vents", "now_ms": MAINTENANT, "uptime_s": 25860, "version": "2.8.1", "health": "ok",
            "logged_in": True, "pipelines": pipes, "crosscheck": []}


def vigie(rxs):
    return {"code": "QVNT", "max_receivers": 4, "receivers": len(rxs),
            "installed_ms": int(datetime(2026, 11, 1, 10, 0, tzinfo=timezone.utc).timestamp() * 1000),
            "pipelines": [{"id": r[0], "label": r[1], "mountpoint": r[2], "receiver": {"model": r[3], "firmware": None, "serial": None, "antenna": None}}
                          for r in rxs],
            "host": {"serial": "RTK-0427-QV"}}


def signal_24h(rxs):
    """Signal moyen de la maquette (pages.py, flux) : 288 points de 5 min ; le récepteur 1 baisse sur
    la dernière heure et demie."""
    n = 288
    rnd = random.Random(11)

    def ser(base, amp, ph, drop=None):
        out = []
        for i in range(n):
            v = base + amp * math.sin(i / 29 + ph) + rnd.uniform(-.35, .35)
            if drop and i >= drop:
                v -= min(4, (i - drop) / 4)
            out.append(round(v, 1))
        return out
    s = [ser(43, 1.2, 0, n - 20), ser(42.5, 1.4, 1.3), ser(38.5, 1.1, 2.1)]
    debut = (HEURE // 300000) * 300000 - 287 * 300000
    pts = []
    for k, r in enumerate(rxs):
        for i in range(n):
            pts.append({"t": debut + i * 300000, "chain": r[0], "up_pct": 100.0, "out_bps": round(r[7] * 1000 / 8), "sats": float(r[5][1]), "cn0": s[k][i]})
    return {"points": pts, "hours": 24, "step_s": 300, "keep_days": 182, "enabled": True, "chain": None}


def historique(rxs):
    """Relevés de la dernière heure (toutes les 10 s) : débit reçu, messages par seconde de la maquette."""
    t = [MAINTENANT - (359 - i) * 10000 for i in range(360)]
    chains = []
    for k, r in enumerate(rxs):
        rnd = random.Random(k + 1)
        base = r[7] * 1000 / 8
        chains.append({"id": r[0], "t": t, "in_bps": [round(base * (1 + .08 * math.sin(i / 37 + k)) + rnd.uniform(-20, 20)) for i in range(360)],
                       "latency_ms": [r[8]] * 360, "cn0": {"1": [float(r[6])] * 360}, "sats": {"G": [8.0] * 360, "E": [8.0] * 360},
                       "types": {m: [hz[k]] * 360 for m, *hz in MSGS if hz[k] is not None}})
    return {"chains": chains, "step_s": 10}


def signal_qc(k):
    """Indicateurs de qualité de la maquette (fenêtre d'une heure : 4, 3 et 11 sauts de cycle)."""
    mp = [{"G1": 0.31, "E1": 0.27, "G2": 0.36}, {"G1": 0.28, "E1": 0.25, "G2": 0.33}, {"G1": 0.52, "E1": 0.44}][k]
    return {"at_ms": HEURE, "windows": 24, "igs_ok_windows": 20, "judged_windows": 24,
            "last": {"mp_rms_m": mp, "mp_rms_sys_m": {}, "slips": [4, 3, 11][k], "phases": 1000, "slips_per_1000": [4.0, 3.0, 11.0][k],
                     "completeness": [0.987, 0.991, 0.942][k], "epochs": 3600, "observed": 1, "expected": 1, "igs_ok": [False, True, False][k]}}


def rapport(rxs):
    return {"hours": 24, "chains": [{"id": r[0], "availability_pct": r[9], "from_ms": MAINTENANT - 86400000, "to_ms": MAINTENANT,
                                      "down_s": 360, "gaps": [{"from_ms": int(datetime(2026, 12, 6, 2, 12, tzinfo=timezone.utc).timestamp() * 1000), "s": 360}],
                                      "latency_ms": {"p50": r[8], "p95": r[8] + 200, "max": r[8] + 900}, "in_bps": r[7] * 1000 / 8,
                                      "sats": {"G": 9.0, "E": 8.0}, "cn0": {"1": float(r[6])}, "types": {}, "signal": signal_qc(k)}
                                     for k, r in enumerate(rxs)]}


def compteurs(rxs):
    return {"chains": [{"id": r[0], "since_ms": MAINTENANT - 30 * 86400000, "lost_24h": r[10], "bytes_today": r[11]} for r in rxs],
            "day_start_ms": MINUIT, "hours": 24, "step_s": 300, "elevation_mask_deg": 10.0, "signal_window_s": 3600}


def carte(rxs):
    """Signal par direction de la maquette (subpages.py, flux_qualite) : chaque case de 10° prend la
    valeur de son secteur de 30° ; le quart sud-ouest est plus faible sous 60°."""
    cells = []
    for el in range(0, 90, 10):
        bande = el // 30
        centre = [15, 45, 75][bande]
        for az in range(0, 360, 10):
            k = az // 30
            sw = 180 <= k * 30 < 270 and centre < 60
            v = (33 + centre / 15) if sw else (40 + centre / 12 + (k % 3) * .6)
            cells.append([az, el, round(v, 1), 100])
    return {"az_step_deg": 10, "el_step_deg": 10, "chains": [{"id": rxs[0][0], "cells": cells}], "days": None, "enabled": True, "hours": 24, "keep_days": 182}


def constellations(rxs):
    """Signal par constellation de la maquette : 96 points (un par quart d'heure)."""
    def walk(seed, n, base, amp, noise):
        r = random.Random(seed)
        return [base + amp * math.sin(i / 23 + seed) + r.uniform(-noise, noise) for i in range(n)]
    s = {"G": walk(5, 96, 44, 1.2, .5), "E": walk(6, 96, 43.5, 1.1, .5), "R": walk(7, 96, 41, 1.3, .6), "C": walk(8, 96, 42, 1.2, .5)}
    debut = (HEURE // 300000) * 300000 - 95 * 900000
    pts = [{"t": debut + i * 900000, "chain": rxs[0][0], "cn0": {k: round(v[i], 1) for k, v in s.items()}, "sats": {k: 8.0 for k in s}} for i in range(96)]
    return {"chain": rxs[0][0], "elevation_min_deg": 15, "enabled": True, "hours": 24, "keep_days": 182, "points": pts, "step_s": 300}


def disponibilite(rxs):
    """30 derniers jours de la maquette (subpages.py, flux_dispo : mêmes tirages)."""
    rnd = random.Random(9)
    jours = [datetime.fromtimestamp((HEURE // 86400000 - 29 + i) * 86400, tz=timezone.utc).strftime('%Y-%m-%d') for i in range(30)]
    chains = []
    for i in (1, 2, 3):
        vals = [round(100 - (rnd.random() ** 30) * 3, 2) for _ in jours]
        if i == 1:
            vals[-1] = 99.58
            vals[12] = 96.1
        if i == 2:
            vals[20] = 98.2
        if i > len(rxs):
            continue
        days = [{"day": d, "availability_pct": v, "down_s": round((100 - v) * 864), "cuts": 1 if v < 100 else 0, "longest": None} for d, v in zip(jours, vals)]
        chains.append({"id": rxs[i - 1][0], "availability_pct": round(sum(vals) / len(vals), 2), "cuts": sum(x["cuts"] for x in days),
                       "down_s": sum(x["down_s"] for x in days), "longest": None, "days": days})
    return {"chains": chains, "days": 30, "enabled": True, "keep_days": 182}


def coupures(rxs):
    """Coupures de la maquette : trois sur tous les récepteurs (Station arrêtée), une sur le récepteur 2."""
    def ms(*a):
        return int(datetime(*a, tzinfo=timezone.utc).timestamp() * 1000)
    out = []
    for debut, s in ((ms(2026, 12, 6, 2, 12), 360), (ms(2026, 11, 19, 21, 5), 3360), (ms(2026, 11, 12, 8, 30), 120)):
        out += [{"chain": r[0], "from_ms": debut, "s": s, "cause": "station", "ongoing": False} for r in rxs]
    if len(rxs) > 1:
        out.append({"chain": rxs[1][0], "from_ms": ms(2026, 11, 26, 13, 40), "s": 1080, "cause": "reception", "ongoing": False})
    out.sort(key=lambda x: -x["from_ms"])
    return {"outages": out, "total": len(out), "days": 30, "keep_days": 182, "enabled": True}


def jeu(page):
    rxs = RX
    api = {"/api/status": status(rxs), "/api/vigie": vigie(rxs), "/api/agents": {"diagnoses": DIAGNOSTICS, "agents": []}}
    if page == 'flux':
        api.update({"/api/vigie/24h": signal_24h(rxs), "/api/flux/report?hours=24": rapport(rxs),
                    "/api/flux/history?minutes=60&points=240": historique(rxs), "/api/flux/compteurs": compteurs(rxs),
                    "/api/pilier": {"chains": []}})
    elif page == 'flux-qualite':
        q = "?chain=" + rxs[0][0] + "&hours=24"
        api.update({"/api/flux/skymap" + q: carte(rxs), "/api/flux/constellations" + q: constellations(rxs),
                    "/api/flux/report?hours=24": rapport(rxs), "/api/flux/compteurs": compteurs(rxs)})
    elif page == 'flux-dispo':
        api.update({"/api/flux/disponibilite?days=30": disponibilite(rxs), "/api/flux/coupures?days=30": coupures(rxs),
                    "/api/flux/report?hours=24": rapport(rxs)})
    else:
        api.update({"/api/flux/history?minutes=60&points=240": historique(rxs), "/api/flux/compteurs": compteurs(rxs)})
    return api


# Écarts vrais (C4).
META_QUALITE = {"selecteur": "main .g > section.c12:nth-child(3) > div:nth-child(1) > span:nth-child(3)", "critere": "C2",
                "raison": "texte réel : la Station mesure les indicateurs sur sa dernière fenêtre (« dernière fenêtre de 60 min » ici), pas sur "
                          "24 heures comme l'écrit la maquette ; la marge automatique (margin-left: auto) suit la longueur du texte",
                "decision": "consignes du chantier des pages Station, D6 et D7 (textes et données réels, rien d'inventé) ; même largeur de panneau"}
# Mesure du 17/12/2026 (finitions) : écart qui ne se produit plus, retiré (gel des jeux, finitions 2) : la pastille
# du nombre d'alertes sur l'onglet Diagnostics est maintenant dessinée par la coquille commune.
ECARTS = {
    'flux-qualite': [META_QUALITE],
}


def ecrire(nom, page):
    j = {"page": page + ".html", "maquette": page + ".html", "api": jeu(page),
         "noms_propres": {"North roof": "Toit nord", "South mast": "Mât sud", "Test bench": "Banc d'essai"},
         "ecarts": ECARTS.get(nom, [])}
    (ICI / (nom + '.json')).write_text(json.dumps(j, ensure_ascii=False, separators=(',', ':')) + '\n')


if __name__ == '__main__':
    ICI.mkdir(parents=True, exist_ok=True)
    for p in ('flux', 'flux-qualite', 'flux-dispo', 'flux-detail'):
        ecrire(p, p)
