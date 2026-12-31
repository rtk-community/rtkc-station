# 11. Événements du hub pour la station — proposition amendée (revue du 1/11/2026)

**Objet.** Qu'une station apprenne ce que le caster décide à son sujet, au moment où il le décide :
mise en quarantaine, rétrogradation, retour à l'actif, alerte ouverte ou close, verdict de position,
nouvelle référence, message de l'opérateur. Aujourd'hui seul le propriétaire est averti (courriel,
Telegram, webhook) ; RTKBase n'en sait rien et son interface affiche « en ligne » alors que le
caster ne diffuse plus la base.

Le sens reste celui du document 8 : **la station interroge, le hub répond**. Aucun appel du hub
vers la station, aucune commande.

## Point d'accès

`GET /api/v1/station/events?after=<seq>&wait_s=30` — portée `status:read`, sa propre source.

- Lecture longue : sans événement nouveau, le hub garde la requête ouverte au plus `wait_s`
  (≤ 60 s) puis rend une liste vide ; la station relance aussitôt (document 7 : recul seulement sur
  erreur).
- `after` : dernier `seq` traité.
- **Rétention du curseur** (amendement) : les événements sont conservés 30 jours (rétention des
  séries du hub). Chaque réponse rend `oldest_available_seq`, `last_seq`, `retention_days` et
  `hub_instance_id`.
- `after + 1 < oldest_available_seq` → `410 events_expired` : des événements ont été purgés ; la
  station se resynchronise **explicitement** (relit l'état, la position, les métadonnées, puis
  repart de `oldest_available_seq − 1`), jamais en silence.
- `after > last_seq` → `409 cursor_ahead` : le curseur vient d'une autre instance du hub ou d'avant
  une restauration ; même resynchronisation, après vérification de `hub_instance_id`.
- Persistance côté station : le curseur est à conserver avec le `hub_instance_id` auquel il se
  rapporte ; un curseur sans instance connue vaut 0.
- **Corps des erreurs 410 et 409** (ajouté le 2/11) : en plus des champs du document 5,
  `oldest_available_seq`, `last_seq` et `hub_instance_id`, pour reprendre sans analyser le texte du
  message. Même règle pour les événements des rovers (R7).

## Réponse (valeurs fictives)

```json
{
  "api_version": "1.0", "mountpoint": "CT01", "hub_instance_id": "8f0c…", "time_scale": "UTC",
  "observed_at_utc": "2026-11-01T15:30:00.412Z", "stale_after_s": 120,
  "oldest_available_seq": 1, "last_seq": 914, "retention_days": 30,
  "events": [
    { "seq": 912, "at_utc": "2026-11-01T14:02:11.000Z", "type": "state_changed",
      "severity": "warning", "message": "base rétrogradée : antenne déplacée (réseau, 3 stations)",
      "data": { "from": "active", "to": "degraded", "by": "watch", "reason": "moved" } },
    { "seq": 913, "at_utc": "2026-11-01T14:02:11.000Z", "type": "alert_opened",
      "severity": "warning", "message": "écart de position soutenu",
      "data": { "alert": "watch:moved:CT01", "offset_enu_m": [0.004, -0.010, 0.210] } },
    { "seq": 914, "at_utc": "2026-11-01T15:30:00.000Z", "type": "operator_message",
      "severity": "info", "message": "maintenance du caster le 3/11 de 22 h à 23 h UTC",
      "data": {} }
  ],
  "next_after": 914
}
```

## Types

| Type | Quand | `data` |
| --- | --- | --- |
| `state_changed` | état de modération de la base modifié (opérateur ou surveillance) | `from`, `to`, `by` (`operator`, `watch`, `hub` si non attribué), `reason` (`manual`, `archive`, `moved`, `restored`, `corrected`) |
| `alert_opened`, `alert_closed` | alerte du hub concernant cette base | identifiant d'alerte, écarts éventuels (jamais de coordonnée) |
| `position_verdict` | changement du verdict du document 9 | `verdict`, `offset_enu_m`, `identifiable` |
| `reference_changed` | nouvelle génération de référence (1005 changée, déclaration du document 9, adoption par l'opérateur ou la surveillance, point ou hauteur d'antenne d'une référence au repère au sol) | `reference_generation`, `source` |
| `advice_changed` | constat du document 10 apparu, disparu ou changé de gravité (comparé chaque minute) | `code`, `present`, `severity` (si présent) |
| `token_rotation_due` | jeton de station à renouveler sous 7 jours (document 2) | `token_id`, `expires_at_utc` |
| `update_key_rotation` | clé de publication du hub changée (contrat 17, § 17.7 bis) | `statement` (`old_key`, `new_key`, `seq`, `hub_instance_id`), `signature_old`, `signature_new` |
| `operator_message` | message libre de l'opérateur à cette base ou à toutes ; proposé par un compte IA et approuvé, il finit par « (rédigé avec une IA, approuvé par un opérateur) », ajouté par le hub C | `proposal` (numéro de la proposition), seulement s'il vient d'un compte IA |
| `update_planned` | une mise à jour de la Station est planifiée pour cette base (document 17) : relire `GET /station/update` | `version`, `not_before_utc`, `not_after_utc`, `rollout_id` |
| `update_reported` | état rapporté par la station pour une mise à jour (document 17) | `update_id`, `state`, `version`, `reason` |

Règles : `seq` croissant par point de montage, sans trou ; chaque événement est rendu tant que la
station ne l'a pas dépassé avec `after` (pas d'accusé de réception séparé) ; aucun secret,
aucune coordonnée ; messages en français, `type` et `data` stables pour la logique.

## Ce que cela demande à RTKBase

Rien avant revue. Une fois adopté : une seule boucle de lecture longue par station ; afficher l'état
de modération et les messages ; ne rien piloter automatiquement à partir d'un événement (un
`state_changed` vers `quarantined` n'arrête pas la source : c'est le caster qui cesse de la diffuser).

## Côté hub

Implémenté le 1/11 : table `station_events` alimentée par déclencheurs (`state_changed`,
`reference_changed`, `alert_opened`, `alert_closed`, `position_verdict`), `operator_message`
(`POST /api/v1/bases/{mp}/station-message`, `*` pour toutes les bases), la route à lecture longue
(≤ 60 s), 410 et 409. `token_rotation_due` **implémenté le 2/11** : à la rotation
d'un jeton (`reason: rotation`, avec `replaced_by` et `valid_until_utc`) et, une fois, quand un jeton
non remplacé expire dans moins de 7 jours (`reason: expiry`). **Ajoutés le 2/11** : `advice_changed`
(constats du document 10 recalculés chaque minute pour chaque base analysée dans l'heure ; une base
sans analyse garde ses constats connus et n'émet rien) ; `by` et `reason` des changements d'état,
posés par le hub dans la transaction (opérateur : `manual` ou `archive` ; surveillance : `moved`,
`restored`, `corrected`).

## Essai local (après accord)

Sur le serveur d'essai : base simulée mise en quarantaine par l'opérateur → `state_changed` rendu en moins de 2 s
à une lecture longue en attente ; reprise avec `after` → aucun doublon ; `after` antérieur à la
rétention → `410 events_expired`.
