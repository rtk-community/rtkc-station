# 1. Contrat d'API versionné — proposition

**Objet.** Qu'une station (RTKBase, Gnssd) écrite contre la v1 continue de fonctionner tant que la v1
existe, et sache quand elle doit changer.

## Règles

- **Préfixe** : `/api/v1/station/…` pour les stations. Un changement incompatible ouvre
  `/api/v2/…`, servi **en parallèle** de v1 pendant au moins 6 mois.
- **Compatible dans v1** (version mineure incrémentée, p. ex. 1.1) : nouveau champ, nouveau point
  d'accès, nouveau paramètre facultatif, nouveau code d'erreur. Le client **ignore les champs qu'il
  ne connaît pas** et traite un code d'erreur inconnu d'après le statut HTTP et `retryable`
  (document 5).
- **Incompatible** (v2 obligatoire) : champ retiré ou renommé, type ou unité changé, sémantique
  modifiée, paramètre devenu obligatoire.
- **En-tête** : `Api-Version: 1.0` sur toutes les réponses. Retrait annoncé par `Deprecation` et
  `Sunset` (RFC 9745, RFC 8594) au moins 6 mois avant.
- **Découverte** : `GET /api/v1/meta`, public, sans secret ni donnée de station :

```json
{ "api_version": "1.0", "server": "rtkc-hub 0.1.0", "time_scale": "UTC",
  "supported": ["v1"], "deprecated": [], "station_scopes": ["status:read", "telemetry:write"] }
```

## Ce que cela demande à RTKBase

Rien avant revue. Une fois adopté : lire `Api-Version` et `supported` au démarrage et refuser de parler
à un hub qui ne sert plus `v1` (message dans l'interface, pas de boucle).

## Côté hub

Implémenté : toutes les routes sous `/api/v1`, `GET /api/v1/meta` (avec l'entrée `rover` et, depuis
le document 17, `update_signing_key`, clé publique Ed25519 des versions publiées),
`Api-Version` sur les routes de station et de rover, routes `/station/*`. Reste à faire :
`Deprecation`/`Sunset` (aucune route n'est encore dépréciée).

## Essai local (après accord)

`curl -s http://192.0.2.8/api/v1/meta` rend la version et les portées ; chaque réponse d'API porte
`Api-Version` (vérifié dans `scripts/e2e.sh`).
