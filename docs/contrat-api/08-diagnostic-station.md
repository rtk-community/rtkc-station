# 8. Diagnostic de la station et avertissement du propriétaire — proposition amendée (revue du 1/11/2026)

**Objet.** Que le hub puisse distinguer, quand une base se dégrade, ce qui relève de l'antenne
(mouvement), de l'accès internet, du récepteur et de son câblage, ou du micro-ordinateur, et en
avertir le propriétaire avec une cause probable plutôt qu'un simple « silence ». Ce document
complète le 3 (santé/fraîcheur, vue du caster) par ce que **seule la station** peut dire d'elle-même,
et décrit ce que le hub fait **déjà** sans aucune donnée de la station.

## Ce que le hub fait aujourd'hui, sans la station (implémenté)

La surveillance automatique du hub (`crates/hub/src/watch.rs`, onglet *Bases › Modération*, API
`/watch`) évalue chaque minute toute base locale ou suivie (QC ou PPP) à partir de ce que le caster
voit :

| Indice | Source | Verdict |
| --- | --- | --- |
| écart PPP soutenu à la référence (médiane sur `sustain_min` minutes de solutions fixées, ≥ 80 % hors seuil) | `base_ppp` (gnss-ppp) | **antenne déplacée** ; saut ou dérive d'après la même fenêtre 24 h plus tôt |
| position RTCM 1005 à plus de 0,5 m de la référence | `stream_qc.pos_dev_m` | antenne déplacée ou nouvelle coordonnée déclarée (confiance moindre) |
| ≥ 4 connexions de la source en une heure, latence triple de l'usuel | sessions, `stream_qc` | **accès internet** |
| ≥ 1 % de trames corrompues | `stream_qc.crc_errors` | **équipement** : câble ou liaison série du récepteur |
| ≥ 20 % d'époques manquantes | `stream_qc.epochs` | équipement : récepteur ou micro-ordinateur saturé |
| satellites < 60 % de l'usuel 24 h | `stream_qc.sats` | équipement : antenne, câble d'antenne, masque |
| aucune donnée depuis `ALERT_SILENT_AFTER_S` (≥ 10 min) | `bases.last_seen_at` | **hors ligne** : micro-ordinateur, alimentation ou accès internet (instable si reconnexions avant le silence) |

Actions (réglables, opérateur) : rétrogradation automatique sur déplacement avéré, quarantaine au-delà
du seuil critique, retour à l'actif quand la position redevient conforme (si c'est la surveillance
qui avait rétrogradé) ; alerte `watch:<verdict>:<mp>` ; notification du propriétaire sur **ses**
canaux (Telegram, webhook, page *Connexion › Mes notifications*).

Limite : vu du caster, « hors ligne » ne distingue pas une coupure internet d'un Raspberry éteint, et
« équipement » reste une inférence. D'où la proposition ci-dessous.

## Proposition : télémétrie de station (ce que RTKBase pourrait déclarer)

Un envoi périodique de la station vers le hub, **optionnel**, dans le cadre des documents 1, 2, 5 et 6
(version, jeton de station, erreurs JSON, `sample_id` idempotent) :

`POST /api/v1/station/telemetry` — portée `telemetry:write`, toutes les 60 s (ou sur changement).

```json
{
  "api_version": "1.0", "mountpoint": "CT01", "sample_id": "6f1c2e0a-3b7d-4c55-9a0e-5d2f8b1c7e44",
  "observed_at_utc": "2026-10-31T10:42:00.000Z", "time_scale": "UTC",
  "host": { "uptime_s": 864000, "load_1": 0.42, "mem_used_pct": 61, "disk_used_pct": 48,
            "cpu_temp_c": 52.1, "throttled": false, "undervoltage": false },
  "network": { "iface": "eth0", "rtt_hub_ms": 23,
               "reconnects_24h": 1, "uplink_kbps": 7.9 },
  "receiver": { "model": "ZED-F9P", "firmware": "HPG 1.32", "port": "/dev/ttyACM0", "baud": 115200,
                "last_byte_age_s": 0.2, "serial_errors_24h": 0, "restarts_24h": 0 },
  "services": { "str2str_main": "running", "str2str_ntrip": "running", "rtkbase_web": "running" },
  "antenna": { "height_m": 0.065, "type": "ANN-MB-00", "serial": "n/a" }
}
```

Règles :

- `sample_id` est un UUID, égal à la clé `Idempotency-Key` de l'envoi (amendement).
- Aucune coordonnée, aucune adresse IP publique, aucun secret dans la télémétrie (la position reste
  du ressort du flux RTCM).
- Envoi **explicite seulement** côté station (pas de collecteur automatique dans ce lot).
- Le hub répond `202 {"accepted": true, "next_after_s": 60}` et peut demander un espacement plus grand.
- Rétention 30 jours (comme le reste), agrégats horaires au-delà.

Réception implémentée le 1/11 (`POST /api/v1/station/telemetry`, idempotence durable, champs
privés refusés, échantillon accepté de −2 s à 1 h d'âge, `next_after_s: 60`). Ce que le hub en
ferait (non implémenté) — des **indices** de cause, jamais une preuve
(amendement) : affiner les verdicts ci-dessus —
`undervoltage`/`throttled` → alimentation ; `serial_errors_24h` ou `last_byte_age_s` élevé →
câble/récepteur ; `rtt_hub_ms` et `reconnects_24h` → accès internet ; `str2str_ntrip` arrêté avec
hôte joignable → service à redémarrer. Et proposer au propriétaire une action précise dans la
notification (« vérifier le câble USB du récepteur » plutôt que « équipement »).

Ajouté le 4/11 (Station de RTK Community, chaînes à plusieurs récepteurs) : dans `receiver`,
`active_input` (rang de l'entrée active), `active_kind` (`série`, `tcp`, `ntrip`, `fichier` : jamais
le port ni l'adresse), `inputs` (nombre d'entrées de la chaîne), `switches` (bascules depuis le
démarrage), `switches_last_hour`, et `crosscheck` (constats du contrôle croisé du groupe
d'antenne : `kind`, `level`, `message`). Le hub en tire les constats `switches_frequent` et
`crosscheck_<nature>` du document 10 : la boucle station → hub → station se ferme sur les
récepteurs eux-mêmes, toujours comme un conseil.

## Ce qui n'est **pas** proposé

- Aucun appel du hub vers la station (pas de SSH, pas de commande série, pas d'API RTKBase appelée
  depuis le hub) : la station envoie, le hub écoute. Conforme aux conditions.
- Aucun redémarrage ni réglage à distance.

## Essai local proposé (le serveur d'essai seulement)

`gnss-sim` gagnerait un envoi de télémétrie fictive (`--telemetry`) : coupure internet simulée
(reconnexions + silence), sous-tension (`undervoltage: true`), erreurs série ; le scénario de
`scripts/e2e.sh` vérifie que le verdict et la notification du propriétaire (webhook local) suivent.
Ajouté après accord sur ce document.

## Enregistrement de la chaîne

Si `GET /api/v1/meta` annonce `recording` dans `station_features`, la Station peut ajouter à son échantillon de télémétrie l’objet facultatif suivant.

```json
{"recording":{"state":"paused","reason":"space","free_bytes":0}}
```

Sans annonce, elle omet l’objet pour rester compatible avec les hubs plus anciens. Un échantillon sans cet objet reste accepté. L’absence de renseignement ne prouve aucune reprise.

| `state` | Sens |
|---|---|
| `off` | Aucun enregistrement demandé pour cette chaîne. |
| `waiting` | Enregistrement demandé, écriture encore à confirmer. |
| `writing` | Les sorties d’enregistrement actives écrivent. |
| `paused` | Au moins un enregistrement est interrompu. |

`reason` est obligatoire pour `paused` et absent dans les autres cas. Les causes admises sont `space` (réserve atteinte), `missing` (volume absent), `unresponsive` (volume sans réponse) et `io` (autre erreur d’écriture). `free_bytes` est un entier positif ou nul, facultatif. Il indique la dernière mesure de place disponible pour l’enregistrement concerné. Sans mesure fiable, la clé est omise. Aucun chemin, nom de disque ou texte libre ne circule.

Pour plusieurs sorties de la même chaîne, une pause prime sur l’attente de données, qui prime sur l’écriture. Si toutes les sorties d’enregistrement sont désactivées ou absentes, l’état est `off`. À état égal, la Station retient la plus petite place libre mesurée. Il ne s’agit pas d’un total entre disques.

Pour le propriétaire de la base, les opérateurs et les administrateurs, la fiche reprend le dernier état observé avec `observed_at_utc` et `stale` (plus de cinq minutes). Un arrêt involontaire ouvre une alerte par base. Une reprise ou un arrêt volontaire plus récent la résout. Un échantillon en retard ne remplace jamais un état plus récent.

## État d'un enregistrement qui s'arrête (`stopping`, lu dans `/api/status`)

Dans `/api/status` de la Station, une sortie d'enregistrement (RINEX ou RTCM brut) arrêtée porte
`stopping` tant que l'arrêt n'est pas fini. Le champ est absent le reste du temps.

| `stopping` | Sens |
|---|---|
| `file` | le fichier en cours se ferme et se publie |
| `clock` | la Station attend que son heure soit sûre pour publier les dernières mesures |
| `space` | la place manque : les dernières mesures sont gardées sur le disque, pas encore publiées |
| `error` | le disque refuse l'écriture pour une autre raison : les mesures sont gardées, pas encore publiées |

La Station réessaie seule. Ce champ n'est pas encore envoyé au hub. Un lecteur traite une valeur
qu'il ne connaît pas comme un arrêt encore en cours.
