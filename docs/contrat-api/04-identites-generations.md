# 4. Identités, générations et instance — proposition amendée (revue du 1/11/2026)

**Objet.** Qu'une station sache sans ambiguïté à quoi se rapporte chaque valeur que le hub lui rend :
quelle session de sa source, quelle coordonnée de référence, quelle instance du hub. Amendement
demandé par un agent : séparer ces trois notions, que la version précédente mélangeait (documents 4
et 9), et ne laisser aucun compteur repartir silencieusement.

## Trois identifiants, quatre compteurs

| Identifiant | Portée | Change quand | Rendu dans |
| --- | --- | --- | --- |
| `hub_instance_id` | tout le hub (UUID) | nouvelle base de données du hub (installation, restauration d'une sauvegarde) : **tous** les compteurs ci-dessous perdent leur sens | toutes les réponses de station et `/meta` |
| `source_generation` | point de montage | nouvelle session de la source : pour une base qui se connecte à ce caster, chaque session de source ouverte par le caster ; pour une base lue sur un autre caster, chaque reprise du flux après plus de 60 s de silence vu par le hub | `status.source.generation` (et `source_generation`), `generations`, `metadata.generation`, `position-check.reference.source_generation` |
| `reference_generation` | point de montage | changement de la coordonnée de référence retenue par le hub (prise dans la 1005, adoption PPP ou réseau, saisie manuelle, remise à la 1005), ou, pour une référence au repère au sol, du point ou de la hauteur d'antenne qui déplacent la position diffusée | `position-check.reference.generation` (et `reference_generation`), `status.position.reference.reference_generation`, `generations` |

| Compteur | Règle |
| --- | --- |
| `status.seq` | numéro de la fenêtre d'analyse (10 s) du point de montage, +1 par fenêtre ; indépendant des générations ; un saut signale des fenêtres perdues ; deux lectures dans la même fenêtre rendent le même `seq` (voir document 3) |
| `events[].seq` | numéro d'événement du point de montage, contigu (document 11) |
| `source_generation`, `reference_generation` | entiers croissants, jamais remis à zéro tant que `hub_instance_id` ne change pas |

Ces compteurs sont tenus **par la base de données du hub** (déclencheurs) : quel que soit le
service qui ouvre une session, adopte une position ou change l'état d'une base, la génération ou
l'événement correspondant est créé dans la même transaction. Aucun compteur n'est remis à zéro ;
une nouvelle instance l'annonce par un `hub_instance_id` différent.

## Ce qui se rattache à quoi

- **État du flux** (document 3) : à la `source_generation` courante. À un changement, la station
  écarte ses valeurs liées à l'ancienne session.
- **Contrôle de position** (document 9) : à la `reference_generation`. Un changement de session de
  source **ne** l'invalide pas ; un changement de référence, si.
- **Écritures** (documents 6, 8, 9, 12) : `If-Match: "<source_generation>"` prouve que la station
  parle depuis la session courante ; la déclaration de changement de référence porte en plus
  `expected_reference_generation` dans son corps.
- **Changement d'instance** : la station vide son cache, remet son curseur d'événements à zéro
  **après** réconciliation explicite (document 11) et le signale localement.

## Historique

`GET /api/v1/station/generations?limit=20` (implémenté sur le hub de test le 1/11/2026) :

```json
{ "api_version": "1.0", "mountpoint": "SIM1", "hub_instance_id": "8f0c…", "time_scale": "UTC",
  "observed_at_utc": "2026-11-01T16:20:00.000Z", "stale_after_s": 300,
  "source_generation": 2, "reference_generation": 3,
  "generations": [
    { "kind": "reference", "generation": 3, "started_at_utc": "2026-11-01T16:12:40.120Z",
      "ended_at_utc": null, "reason": "réseau" },
    { "kind": "source", "generation": 2, "started_at_utc": "2026-11-01T16:05:10.004Z",
      "ended_at_utc": null, "reason": "stream_resumed", "caster_session_id": null, "bytes": 4930400 } ] }
```

`reason` : `source_connected`, `stream_resumed`, `first_seen` (source) ; la nouvelle origine de la
référence (`rtcm1005`, `ppp`, `réseau`, `manual`, `none`) pour une référence. Pas d'adresse IP.

## Côté hub

Implémenté le 1/11 (migration `0016_station_api.sql`) : `hub_instance`, `station_state`,
`station_generations`, numéro de fenêtre QC, déclencheurs. **Ajoutés le 2/11** (migration `0025`)
dans chaque entrée de `generations` : `caster_session_id`, identifiant interne au caster de la
session de source qui a ouvert la génération (bases locales, `reason: source_connected` ; `null`
sinon), et `bytes`, octets reçus pendant une génération de source (`null` pour une référence).
**Depuis la migration `0069` (2/12/2026)**, `bytes` est un cumul tenu à jour à chaque fenêtre
d'analyse, au lieu d'être recompté à chaque lecture : les fenêtres purgées après 30 jours restent
comptées. Pour une génération déjà ouverte au moment de la migration, le cumul part de la somme
des fenêtres encore conservées ce jour-là (les fenêtres purgées avant restent non comptées) ; pour
une génération ouverte après, il compte tout depuis son début.

## Essai local

`scripts/station-api-check.py` (dans `scripts/e2e.sh`) : générations cohérentes entre `status`,
`generations` et `position-check`, `seq` croissant entre deux lectures à 11 s. À ajouter : base
simulée coupée et relancée trois fois → trois générations de source, référence inchangée ;
adoption d'une position → nouvelle génération de référence seulement.
