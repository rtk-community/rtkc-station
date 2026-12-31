# 9. Contrôle de position par le réseau — proposition amendée (revue du 1/11/2026)

Le contrôle de position est indépendant de la livraison du programme
([contrat 17](17-mises-a-jour.md)). Une mise à jour ne déclare aucun déplacement
et ne vaut jamais acceptation d'une nouvelle position.

**Objet.** Rendre à la station ce que le hub sait de la position de son antenne : contrôle par les
bases voisines (lignes de base RTK), ajustement réseau (quelle station a bougé), PPP, dérive dans
le temps. Aujourd'hui seul l'opérateur du hub le voit ; le propriétaire de la base n'en sait rien
tant qu'il n'est pas averti d'un déplacement. Et, en retour, permettre à la station de **déclarer**
un changement volontaire de coordonnée pour qu'il ne soit pas pris pour un déplacement.

## Points d'accès

- `GET /api/v1/station/position-check` — portée `status:read`, sa propre source uniquement.
- `GET /api/v1/station/position-check/history?hours=168` — même portée, points agrégés.
- `POST /api/v1/station/reference-change` — portée `reference:declare` (nouvelle, facultative),
  `Idempotency-Key` obligatoire (document 6).

## Réponse du contrôle (valeurs fictives)

Uniquement des **écarts** à la position déclarée par la station (sa 1005), jamais de coordonnée :
la station connaît la sienne, le hub ne la réécrit pas.

```json
{
  "api_version": "1.0", "mountpoint": "CT01",
  "observed_at_utc": "2026-11-01T15:00:00.000Z", "time_scale": "UTC", "stale_after_s": 120,
  "hub_instance_id": "8f0c…",
  "reference": { "source": "rtcm1005", "ref_frame": "ETRF2000", "generation": 3, "reference_generation": 3,
                 "source_generation": 2 },
  "accuracy_qualified": false,
  "verdict": "stable",
  "methods": {
    "network": { "verdict": "stable", "identifiable": true, "stations_linked": 3,
                 "offset_enu_m": [0.001, -0.002, 0.004], "final_weight": 1.0 },
    "rtk_links": [
      { "reference": "CT02", "baseline_km": 12.4, "status": "fixed", "fixed_ratio": 0.97,
        "offset_enu_m": [0.002, -0.001, 0.006], "sigma_u_m": 0.008,
        "common_signals": "G1C G2W G5Q E1C E5Q C2I C6I" }
    ],
    "ppp": { "status": "fixed", "offset_enu_m": [0.004, 0.003, -0.011], "sigma_u_m": 0.015 }
  },
  "drift_mm_per_day": { "e": 0.1, "n": -0.2, "u": 0.3, "over_hours": 168 },
  "suggested_delta_enu_m": null
}
```

| Champ | Définition |
| --- | --- |
| `reference.generation` | `reference_generation` du document 4 : les écarts se rapportent à **cette** référence ; `source_generation` est donnée pour information (un changement de session n'invalide pas le contrôle) |
| `reference.ref_frame` | repère de la position retenue par le hub : `ETRF2000` ou `ITRF2020` ; `null` si la base n'a pas de position. Champ facultatif, ajouté le 29/12/2026 : une Station plus ancienne l'ignore, un hub plus ancien ne l'envoie pas |
| `verdict` | `stable`, `moved` (déplacement attribué à cette station), `ambiguous` (deux stations seulement, ou réseau non identifiable), `unknown` (pas assez de données ou ajustement de plus de 10 min) |
| `accuracy_qualified` | toujours `false` : ni le verdict, ni le PPP, ni la fixation RTK ne qualifient la précision de la station |
| `methods.network` | ajustement réseau : déplacement estimé de **cette** station, poids final (≪ 1 : c'est elle qui a bougé) |
| `rtk_links` | une entrée par voisine utilisée ; `offset_enu_m` est l'écart de la station calculé depuis la position déclarée de la voisine |
| `drift_mm_per_day` | pente sur l'historique réseau, publiée seulement au-delà de 6 points sur 6 h |
| `suggested_delta_enu_m` | écart à **ajouter à la coordonnée déclarée** (la 1005 de la station). Renseigné si `verdict = moved` (déplacement estimé par le réseau), et/ou si la référence retenue par le hub n'est plus la 1005 (adoption PPP, correction réseau, saisie de l'opérateur) : l'écart référence − 1005 s'y ajoute, dès 1 cm ; une référence au repère au sol est d'abord ramenée à l'ARP, et sans hauteur d'antenne sûre cet écart n'est pas donné. **Le hub ne l'applique jamais** ; le propriétaire décide (dans RTKBase, ou par le bouton « Appliquer la correction » de Station de RTK Community) |
| `suggested_delta_basis` | provenance de l'écart suggéré : `network`, `hub_reference` ou `network+hub_reference` ; `null` sans suggestion (ajouté le 4/11) |

## Repère, époque, point de référence et incertitude (amendement)

- **Repère des écarts.** Est, nord, haut locaux à la station, en mètres, **différences** entre une
  estimation du hub et la référence retenue (`reference.source`). Aucun repère absolu n'est affirmé.
- **Repère de la position retenue.** `reference.ref_frame` permet à la Station de le comparer à celui
  qu'elle a déclaré. S'ils diffèrent, la Station n'applique pas la correction suggérée : son API locale
  répond `409 frame_mismatch` (« Les repères du hub et de la Station sont différents. »). Elle tient pour
  un même repère, comme le hub, `ITRF2020`, `IGS20`, `ITRF` et `WGS84` d'une part, `ETRF2000`, `ETRS89` et
  `RGF93` (`v2`, `v2b`) d'autre part. Ce refus reste entre la Station et sa page : rien n'est envoyé au hub.
- **Lignes de base et réseau.** Écarts relatifs entre stations : ils ne dépendent pas, au premier
  ordre, du repère des coordonnées déclarées, à condition que toutes les références du réseau
  soient dans le même repère et à la même époque. Le hub ne le vérifie pas ; c'est une hypothèse
  d'exploitation, à confirmer par l'opérateur.
- **PPP.** Le PPP du hub produit des positions dans le repère des orbites utilisées (radiodiffusées
  ou SSR, proche de l'ITRF courant, époque d'observation). Une référence déclarée en ETRF ou à une
  époque de référence en diffère de plusieurs centimètres en Europe : l'écart PPP n'est **pas**
  superposable à la référence sans transformation, et n'est rendu qu'à titre indicatif. Le hub fait la
  conversion de repère avant de calculer l'écart ; il ne rattrape le mouvement du sol que si la position
  porte une date et une vitesse (`docs/hub-c/point-reference.md`).
- **Point de référence.** La 1005 est la position du point de référence d'antenne (ARP) : les
  écarts se rapportent à l'ARP. Aucune hauteur d'antenne n'est ajoutée à la 1005 ni retranchée par le
  hub (document 12).
- **Incertitude.** `sigma_u_m` est l'écart-type formel du filtre (bruit), pas une exactitude ; il
  ignore les multitrajets, les variations de centre de phase non corrigées et les erreurs de
  référence des voisines.

## Déclaration d'un changement volontaire

Quand le propriétaire modifie la coordonnée de sa base (nouvelle mesure, déplacement assumé de
l'antenne, prise en compte de `suggested_delta_enu_m`), RTKBase le signale **avant** que la
nouvelle 1005 parte :

```json
{ "mountpoint": "CT01", "effective_at_utc": "2026-11-01T16:00:00.000Z",
  "reason": "antenna_moved", "expected_reference_generation": 3,
  "comment": "antenne déplacée sur le mât nord" }
```

`reason` ∈ `new_survey`, `antenna_moved`, `network_suggestion`, `correction`. En-têtes
`Idempotency-Key` (UUID) et `If-Match: "<source_generation>"`. `412` si
`expected_reference_generation` n'est plus la référence courante. Réponse 202 pour la génération 3 en cours avant lecture de la nouvelle coordonnée.

```json
{
  "accepted": true, "kind": "reference_change", "mountpoint": "CT01",
  "declaration_id": 42, "reference_generation": 3, "applied": false,
  "time_scale": "UTC", "accepted_at_utc": "2026-12-01T10:00:00Z",
  "note": "déclaration enregistrée ; la nouvelle coordonnée sera lue dans la prochaine 1005"
}
```

Le changement attendu ne déclenche pas d’alerte « antenne déplacée » lors de la lecture de la nouvelle référence.
La déclaration ne contient **pas** la coordonnée : le hub
la lit dans la prochaine 1005. Sans déclaration, le comportement actuel reste (saut de 1005 traité
comme un déplacement possible, avec confiance moindre).

## Application par Station de RTK Community (4/11)

Station de RTK Community affiche l'écart suggéré dans sa page (« Ce que le Hub de RTK Community dit de votre
base ») avec un bouton **Appliquer la correction**. Rien n'est appliqué sans le **code d'action**
du propriétaire (fichier `secrets/action-code` à côté de `station.toml`, créé au premier
démarrage et rappelé dans le journal de la station) ; avec la double authentification
(`--enable-action-totp`, secret `secrets/action-totp`), c'est le code du moment de l'application
d'authentification, valable une fois, et le code fixe ne vaut plus (`action_auth` vaut alors
`totp` dans `/api/status`). `POST /api/correction/apply` (API locale de la station) :

1. vérifie le code (cinq erreurs : 30 s d'attente) ;
2. relit `position-check` sur le hub : l'écart demandé doit être celui suggéré **maintenant**
   (1,5 mm près), sous 5 m, lecture de moins de dix minutes ; la station n'applique jamais un
   écart libre, seulement celui que le hub a calculé et que le propriétaire a vu ;
3. **déclare d'abord** le changement au hub (`reason = network_suggestion`,
   `expected_reference_generation` = celle du contrôle, idempotent) ; refus du hub (dont portée
   `reference:declare` absente du jeton) → rien n'est appliqué ;
4. réécrit `station.toml` sur place (seule la valeur `ecef` ou `llh` de la chaîne change,
   commentaires conservés) après copie `station.toml.avant-correction-<date>`, puis inscrit une
   ligne dans `corrections.jsonl` (date, chaîne, écart, déclaration — jamais la coordonnée) ;
5. s'arrête avec le code de sortie **76** ; systemd (`Restart=always`), le conteneur
   (`restart: unless-stopped`) ou le script de supervision relancent la station, qui émet la
   nouvelle 1005.

Une chaîne dont la coordonnée vient du récepteur (pas de `ecef`/`llh` dans `station.toml`) ne
peut pas être corrigée ainsi : la station le dit, la coordonnée est à changer dans le récepteur.

## Côté hub, après la déclaration (4/11)

La première 1005 **différente** vue par le hub après une déclaration non consommée (effective dans
les 7 derniers jours ou l'heure qui vient) devient la référence (`ref_source = rtcm1005`), quelle
que soit la référence retenue jusque-là (ancienne 1005, adoption PPP, correction réseau) :
déclencheur `base_positions_apply_declaration` (migration 0041), qui marque la déclaration
appliquée (`applied_at`) et lève les alertes `watch:moved`, `watch:declared` et `ppp:offset` de la
base ; le déclencheur de `bases` ouvre la nouvelle génération de référence et émet
`reference_changed`. Vérifié dans `scripts/e2e.sh` (section « correction du hub appliquée par
Station de RTK Community »).

## Ce que cela demande à RTKBase

Lecture disponible dans la copie PC d’un agent (toutes les 300 s) ; déclaration facultative,
**non raccordée pendant la campagne PPP protégée**. Aucun écart n'est appliqué par la station sans
décision du propriétaire.

## Côté hub

Implémenté le 1/11 : `GET /api/v1/station/position-check` et `/history` (points horaires), avec
`suggested_delta_enu_m` quand le réseau désigne la station ; `POST /api/v1/station/reference-change`
(déclaration enregistrée avec idempotence durable, événement `reference_change_declared`, **jamais
appliquée** : `"applied": false`). `expected_reference_generation` est facultatif (vérifié s'il est
présent), pour rester compatible avec le client actuel d’un agent. **Usage par la surveillance
implémenté le 2/11** : si la station a déclaré un changement (effectif dans les 7 derniers jours, ou
dans l'heure qui vient), un verdict « antenne déplacée » ne lève plus l'alerte `watch:moved` ni
aucune action automatique (rétrogradation, quarantaine, correction) ; une alerte d'information
`watch:declared` dit « écart attendu » avec la raison et la date déclarées. Au-delà de 7 jours sans
nouvelle 1005 conforme, le comportement ordinaire reprend. Vérifié seulement par l'absence de
régression de `scripts/e2e.sh` (pas encore de scénario dédié).

## Essai local (après accord)

Sur le serveur d'essai, avec `gnss-sim world` : trois bases simulées, l'une déclarée à 0,2 m de sa vraie
position → `verdict = moved` et `suggested_delta_enu_m` à quelques mm du décalage simulé ;
déclaration d'un changement puis nouvelle 1005 → nouvelle génération, aucune alerte ; deux bases
seulement → `ambiguous`.
