# 3. Santé et fraîcheur des flux — proposition amendée (revue du 1/11/2026)

**Objet.** Qu'une station sache, sans dater elle-même ce qu'elle reçoit, si l'état que le hub lui rend
est courant, et à quoi ressemble son flux vu du caster (réponse aux propositions P-4, P2 et P3 de
l'étude du 25/10).

## Points d'accès

- `GET /api/v1/station/status` : jeton de station, portée `status:read`, sa propre source uniquement.
- `GET /api/v1/streams/{mp}/health` : même contenu pour les comptes humains (`viewer` et plus).

## Réponse (implémentée le 1/11 ; valeurs d'une base simulée)

Plus aucune coordonnée, même celle de la station (amendement) : seulement des écarts et des
indicateurs.

```json
{
  "api_version": "1.0", "mountpoint": "SIM1", "hub_instance_id": "8f0c…", "time_scale": "UTC",
  "observed_at_utc": "2026-11-01T16:20:10.004Z", "seq": 1852, "stale_after_s": 30, "state": "active",
  "source": { "connected": true, "generation": 2, "source_generation": 2,
              "connected_since_utc": "2026-11-01T16:05:10.004Z" },
  "stream": {
    "window_s": 10, "last_frame_at_utc": "2026-11-01T16:20:09.612Z", "age_s": 0.392,
    "bytes": 5480, "frames": 34, "crc_errors": 0, "epochs": 10,
    "latency_ms": { "avg": 588.8, "max": 640.0, "gps_utc_offset_s": 18 },
    "types": { "1005": 1, "1077": 10, "1097": 10 },
    "last_received_utc": { "1005": "2026-11-01T16:20:05.210Z", "1033": "2026-11-01T16:19:40.110Z",
                           "1077": "2026-11-01T16:20:09.612Z", "1097": "2026-11-01T16:20:09.640Z" },
    "satellites": { "G": 11, "E": 8 }, "bands": { "G": ["L1", "L2"], "E": ["E1", "E5a"] }
  },
  "position": { "has_1005": true, "has_1033": true,
                "reference": { "source": "rtcm1005", "present": true, "reference_generation": 3 },
                "delta_1005_vs_reference_m": 0.004 },
  "health": { "score": 96, "detail": { "disponibilite": 30, "latence": 15, "completude": 20,
                                         "satellites": 15, "bandes": 10, "position": 6 } }
}
```

| Champ | Définition |
| --- | --- |
| `observed_at_utc` | fin de la fenêtre d'analyse (10 s) qui a produit ces valeurs, horloge du serveur (NTP) |
| `seq` | numéro de la fenêtre, +1 par fenêtre ; un saut signale des fenêtres perdues |
| `stale_after_s` | au-delà de `observed_at_utc + stale_after_s`, la réponse ne vaut plus pour l'état courant |
| `source.generation` | `source_generation` du document 4 (session de la source) |
| `stream.age_s` | `observed_at_utc − last_frame_at_utc` |
| `latency_ms` | réception moins époque MSM, avec le décalage GPS–UTC utilisé déclaré |
| `delta_1005_vs_reference_m` | distance 3D entre la 1005 reçue et la référence retenue par le hub ; indicateur de cohérence, pas de précision |
| `health` | score 0–100 et barème publié (`docs/exploitation.md`) ; jamais une qualification de précision |

**Même fenêtre lue deux fois** (accord du 1/11). Deux lectures dans la même fenêtre rendent
le même `seq` et **un contenu strictement identique, octet pour octet** : tout ce que montre la
réponse (état de la base, référence et générations, dernière trame, connexion, détail du score)
est photographié à l'écriture de la fenêtre (migration `0018`). Le client garde alors son cache
et ses dates d'origine ; un même `seq` avec un contenu différent reste refusé ; une réponse déjà
périmée ne redevient pas fraîche par répétition. Conséquence : après un changement de référence,
`status` ne le montre qu'à la fenêtre suivante (≤ 10 s), alors que `position-check` le montre
aussitôt ; le client compare les deux et relit plus tard.

## Ce que cela demande à RTKBase

Fait dans la copie PC d’un agent : date du serveur préservée, âge monotone, expiration. Seul point
ouvert : le `seq` égal ci-dessus.

## Côté hub

Implémenté le 1/11 : `GET /api/v1/station/status`, `seq` par fenêtre, générations.
`GET /api/v1/streams/{mp}/health` **ajouté le 2/11** : même corps, octet pour octet à fenêtre
égale (vérifié par `scripts/e2e.sh`) ; lecteur, opérateur et administrateur voient toutes les bases,
un propriétaire les siennes (`403 forbidden` sinon) ; `404 not_found` pour une base inconnue.
`stream.last_received_utc` **ajouté le 2/11** (migration `0027`) : pour chaque type de message vu
depuis le démarrage de l'analyse, date de sa dernière réception (UTC, ms), photographiée avec la
fenêtre ; un type qui ne vient plus garde sa dernière date (utile pour une 1033 ou des éphémérides
espacées). `null` pour une fenêtre écrite avant la migration.

**Sans analyse** (précision du 10/11) : tant que le contrôle qualité n'a écrit aucune fenêtre pour
la base (base tout juste créée ou appairée, suivi désactivé, flux absent), `status` répond
`409 no_observation` (`retryable`, `retry_after_s` 30), et `stream-advice` de même (120 s). Ce
n'est pas une panne de la liaison : le hub a répondu et accepté le jeton. Station de RTK Community garde
alors l'état « Relié au hub » et montre le message dans les détails de la liaison ; elle ne dit
plus « hub momentanément injoignable ».

## Essai local

`scripts/station-api-check.py` (dans `scripts/e2e.sh`, et sur le hub de test par
`scripts/api-station-banc.sh`) : en-têtes, enveloppe, dates, fraîcheur, `seq` croissant entre deux
lectures à 11 s, aucune coordonnée ni aucun secret. À ajouter : source coupée (le hub cesse de dater,
la réponse devient périmée).
