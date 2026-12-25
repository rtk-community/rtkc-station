#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Jeux de comparaison de la page Accueil de la Station (tests/vigie/accueil*.json) : réponses de
l'API de la Station qui donnent les valeurs de la maquette (docs/maquettes/station-accueil/vigie/,
generateur/gen.py : mêmes satellites, mêmes courbes, mêmes récepteurs), pour le banc
scripts/vigie-comparer.cjs (protocole, septième amendement). Rien de ces jeux n'est servi par la
Station : ils remplacent la Station pendant la mesure seulement.

Usage : python3 tools/vigie_jeux_accueil.py   (récrit les quatre jeux, avec leurs écarts : ECARTS)."""
import json
import math
import random
from datetime import datetime, timezone
from pathlib import Path

ICI = Path(__file__).resolve().parent.parent / 'tests' / 'vigie'
MAINTENANT = int(datetime(2026, 12, 6, 9, 29, 14, tzinfo=timezone.utc).timestamp() * 1000)
HEURE = int(datetime(2026, 12, 6, 9, 29, 0, tzinfo=timezone.utc).timestamp() * 1000)
SATS = [
    ("G", "05", 40, 62, 48), ("G", "07", 310, 35, 44), ("G", "09", 205, 22, 38), ("G", "13", 120, 48, 46), ("G", "14", 75, 15, 36),
    ("G", "17", 255, 70, 49), ("G", "19", 160, 30, 42), ("G", "20", 340, 55, 47), ("G", "30", 20, 12, 36), ("G", "27", 222, 7, 27),
    ("E", "02", 95, 66, 48), ("E", "07", 280, 25, 41), ("E", "08", 185, 44, 45), ("E", "11", 330, 18, 37), ("E", "12", 55, 33, 43),
    ("E", "24", 230, 52, 46), ("E", "25", 140, 14, 36), ("E", "36", 10, 75, 49),
    ("R", "03", 300, 60, 45), ("R", "04", 245, 28, 39), ("R", "10", 65, 50, 44), ("R", "11", 115, 20, 37), ("R", "20", 170, 58, 45),
    ("R", "21", 350, 30, 41), ("R", "12", 238, 9, 29),
    ("B", "19", 215, 40, 43), ("B", "20", 85, 24, 39), ("B", "23", 30, 45, 45), ("B", "28", 265, 15, 35), ("B", "29", 150, 68, 47),
    ("B", "30", 320, 42, 44), ("B", "36", 190, 12, 35), ("B", "37", 100, 38, 42), ("B", "46", 5, 28, 40), ("B", "33", 212, 6, 26),
]
SYS = {"G": "G", "E": "E", "R": "R", "B": "C"}


def ciel(etat, n=None):
    out = []
    for s, prn, az, el, cn in SATS[:n] if n else SATS:
        if etat == "alerte" and 185 <= az <= 265 and el < 60:
            cn -= 9
        # Satellite « vu mais pas utilisé » de la maquette (C/N0 < 28) : vu sans signal mesuré.
        cnr = {"1C": float(cn)} if cn >= 28 else {}
        out.append({"sat": SYS[s] + prn, "sys": SYS[s], "az": float(az), "el": float(el), "cnr": cnr})
    return out


def series(etat):
    rnd = random.Random(7)
    sat, sig, deb, up = [], [], [], []
    for i in range(288):
        a = 31.2 + 1.8 * math.sin(i / 23 - 0.6) + 1.1 * math.sin(i / 7 + 1)
        b = 43 + 1.2 * math.sin(i / 31 + 2) + rnd.uniform(-.4, .4)
        c = 5.8 + .3 * math.sin(i / 17) + rnd.uniform(-.15, .15)
        u = 100.0
        if i in (200, 201):
            c, u = 0, 40.0
        if etat == "alerte" and i >= 268:
            k = min(1, (i - 268) / 8)
            a -= 2 * k
            b -= 4.2 * k
        if etat == "panne" and i >= 278:
            c, u = 0, 0.0
        sat.append(max(26, min(35, round(a))))
        sig.append(round(b, 1))
        deb.append(round(c * 1000 / 8))
        up.append(u)
    return sat, sig, deb, up


def jeu(etat):
    rx = [("toit", "Toit nord", "Septentrio mosaic-X5", "4.14.4", "QVNT", 7, None),
          ("mat", "Mât sud", "Unicore UM980", "1.1.4", "QVNS", 3, 34),
          ("banc", "Banc d'essai", "Quectel LC29H", "1.32", "QVNE", 1, 29)]
    panne = etat == "panne"
    pipes, ident, pts = [], [], []
    sat, sig, deb, up = series(etat)
    debut = (HEURE // 300000) * 300000 - 287 * 300000
    for k, (cid, lab, mod, fw, mp, cl, nsat) in enumerate(rx):
        sortie = {"kind": "ntrip", "label": "127.0.0.1:2101/" + mp, "state": "error" if panne else "connected",
                  "clients": 0 if panne else cl, "sessions": 0 if panne else cl, "bytes_sent": 51234567, "connected_since_ms": None if panne else MAINTENANT - 25860000,
                  "last_error": "Plus rien ne part vers le point de montage " + mp + " depuis 09:42" if panne else None}
        pipes.append({"id": cid, "active_input": 0,
                      "inputs": [{"label": "série /dev/ttyACM" + str(k), "state": "receiving", "last_error": None}],
                      "outputs": [{"kind": "file", "label": "fichiers", "state": "writing", "bytes_sent": 1, "clients": 0}, sortie],
                      "obs": {"latency_ms": 8, "satellites": {}},
                      "sky": ciel(etat, nsat) if nsat else ciel(etat),
                      "types": {m: {"count": 1, "last_ms": MAINTENANT} for m in ("1006", "1033", "1077", "1087", "1097", "1127", "1230")}})
        ident.append({"id": cid, "label": lab, "mountpoint": mp, "receiver": {"model": mod, "firmware": fw, "serial": None, "antenna": None}})
        for i in range(288):
            o = (0 if panne and i >= 278 else deb[i] * (1 if k == 0 else (0.88 if k == 1 else 0.57)))
            pts.append({"t": debut + i * 300000, "chain": cid, "up_pct": up[i], "out_bps": round(o), "sats": float(sat[i]), "cn0": sig[i]})
    diag = []
    if etat == "alerte":
        diag = [{"level": "warning", "title": "Signal affaibli au sud-ouest", "class": "diag.sky", "since_utc": "2026-12-06T07:52:00Z", "chains": ["toit"],
                 "cause": "8 satellites sont passés sous 35 dB-Hz dans la même direction",
                 "actions": ["Cause fréquente : un obstacle nouveau devant l'antenne (branche, engin, bâche) ou de l'eau sur l'antenne"]},
                {"level": "warning", "title": "Liaison au hub instable", "class": "diag.internet", "since_utc": "2026-12-06T08:31:00Z", "chains": [],
                 "cause": "3 coupures brèves en 1 h", "actions": ["L'envoi vers le caster n'est pas touché, mais le hub ne voit plus la station en continu"]}]
    if panne:
        diag = [{"level": "critical", "title": "Diffusion arrêtée : le boîtier n'a plus Internet", "class": "diag.internet", "since_utc": "2026-12-06T08:42:00Z", "chains": [],
                 "cause": "La passerelle du site (192.0.2.1) ne répond pas. Le récepteur fonctionne",
                 "actions": ["À vérifier sur place : la box ou le routeur est allumé, le câble réseau du boîtier est branché, le forfait 4G n'est pas épuisé"]}]
    hub = {"state": "error" if panne else "ok", "url": "https://127.0.0.1:8443", "metadata_revision": 214,
           "last_error": "Plus de réponse depuis 09:42" if panne else None, "next_try_ms": MAINTENANT + 24000 if panne else None,
           "update": None if panne else {"update_id": 9, "rollout_id": 3, "not_before_utc": "2026-12-06T00:00:00Z", "not_after_utc": "2026-12-20T00:00:00Z",
                                          "release": {"version": "2.9.0", "notes": "reprise plus rapide après une coupure Internet, suivi de BeiDou B2b, correctif de sécurité sur l'accès à cette page."}}}
    hubpts = [{"t": HEURE - 600000 * j, "mean_ms": 40.0, "max_ms": 60, "n": 30, "fail": (1 if etat == "alerte" and j < 3 else 0)} for j in range(12)]
    jr = [{"at_utc": "2026-12-06T02:18:00Z", "level": "good", "title": "Diffusion rétablie d'elle-même après 6 min d'arrêt."},
          {"at_utc": "2026-12-06T02:12:00Z", "level": "warn", "title": "Liaison au caster coupée : Internet absent sur le site."},
          {"at_utc": "2026-12-05T17:40:00Z", "level": "info", "title": "Nouveaux réglages reçus du hub, révision 214."},
          {"at_utc": "2026-12-03T10:00:00Z", "level": "info", "title": "Position de référence validée par le hub."}]
    if etat == "alerte":
        jr = [{"at_utc": "2026-12-06T08:31:00Z", "level": "warn", "title": "Première coupure de la liaison au hub (18 s)."},
              {"at_utc": "2026-12-06T07:52:00Z", "level": "warn", "title": "Signal en baisse au sud-ouest."}] + jr[:2]
    if panne:
        jr = [{"at_utc": "2026-12-06T08:42:00Z", "level": "crit", "title": "Hub et caster injoignables en même temps."}] + jr[:3]
    rnd = random.Random(3)
    pil = [{"t": HEURE - 1800000 * j, "chain": "toit", "src": "pilier", "enu_m": [round(rnd.gauss(2, 7) / 1300, 4), round(-rnd.gauss(-2, 8) / 1300, 4), 0.0],
            "sigma_enu_m": None, "fixed_pct": 100.0, "state": "ok"} for j in range(46)]
    api = {
        "/api/status": {"name": "Ferme des Quatre-Vents", "now_ms": MAINTENANT, "uptime_s": 25860, "version": "2.8.1", "health": "ok",
                        "logged_in": True, "pipelines": pipes, "hub": hub, "hubs": [hub]},
        "/api/vigie": {"code": "QVNT", "max_receivers": 4, "receivers": len(rx),
                       "installed_ms": int(datetime(2026, 11, 12, 10, 0, tzinfo=timezone.utc).timestamp() * 1000),
                       "pipelines": ident, "host": {"serial": "RTK-0427-QV"}},
        "/api/agents": {"diagnoses": diag, "agents": []},
        "/api/vigie/24h": {"points": pts, "hours": 24, "step_s": 300, "keep_days": 182, "enabled": True, "chain": None},
        "/api/position": {"pipelines": [{"id": "toit", "declared": True, "llh": [47.21836412, -0.61294785, 87.412], "antenna_height_m": 1.62}]},
        "/api/pilier": {"chains": [{"id": "toit", "median_enu_m": [0.007, 0.008, 0.002], "last": {"sigma_enu_m": [0.006, 0.005, 0.014]},
                                    "window_s": 86400, "state": "ok", "reference": "voisine"}]},
        "/api/pilier/history": {"points": pil, "hours": 24, "step_s": 300, "enabled": True, "chain": None},
        "/api/hub/history": {"points": hubpts, "rtt_ms": 412.0 if etat == "alerte" else 38.0, "usual_ms": 40.0, "enabled": True, "hours": 24, "step_s": 300},
        "/api/journal/etats": {"entries": jr},
        "/api/update": {"version": "2.8.1", "pending": None},
        "/api/monitor": {"host": {"hostname": "192.0.2.47", "uptime_s": 41 * 86400 + 3600, "cpu_pct": 12.0, "temp_c": 46.0,
                                  "disk_total_gb": 96.0, "disk_used_pct": 39.6}},
    }
    return api


# Écarts vrais (C4).
def texte_signal(selecteur):
    """Marge automatique placée à droite d'un texte « utilisés » de la maquette, devenu « avec signal reçu »."""
    return {"selecteur": selecteur, "critere": "C2",
            "raison": "la maquette écrit « utilisés » ; la Station sait seulement que le signal du satellite est mesuré et écrit "
                      "« avec signal reçu » ; la marge automatique qui aligne le texte à droite suit la longueur du texte",
            "decision": "texte exact (la Station ne sait pas si un satellite sert à un calcul)"}


SIGNAL = [texte_signal("main section.p.c5 > div:first-child > span:nth-child(3)"),
          texte_signal("main section.p.c4 > div:nth-child(2) > div > div:nth-child(1) > span:nth-child(4)"),
          texte_signal("main section.p.c8 > div.g3 > div:nth-child(1) > div:nth-child(1) > span:nth-child(2)")]
ECARTS = {nom: SIGNAL for nom in ("accueil", "accueil-alerte", "accueil-panne", "accueil-injoignable")}


def ecrire(nom, maquette, api, muet=None):
    ecarts = ECARTS.get(nom, [])
    j = {"page": "accueil.html", "maquette": maquette, "api": api,
         "noms_propres": {"North roof": "Toit nord", "South mast": "Mât sud", "Test bench": "Banc d'essai",
                          "Receiver 1 · North roof": "Receiver 1 · Toit nord"},
         "ecarts": ecarts}
    if muet:
        j["muet"] = muet
    (ICI / (nom + '.json')).write_text(json.dumps(j, ensure_ascii=False, separators=(',', ':')) + '\n')


if __name__ == '__main__':
    ICI.mkdir(parents=True, exist_ok=True)
    ecrire('accueil', 'accueil.html', jeu('normal'))
    ecrire('accueil-alerte', 'accueil-alerte.html', jeu('alerte'))
    ecrire('accueil-panne', 'accueil-panne.html', jeu('panne'))
    ecrire('accueil-injoignable', 'accueil-injoignable.html', jeu('normal'), muet=180000)
