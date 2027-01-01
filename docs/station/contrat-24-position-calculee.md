# 24 — Position calculée par la Station

> Valeurs fictives. Ce texte fait foi ; la Station le recopie.

## Objet

La Station calcule la position de sa base et l'envoie au hub, qui la **contrôle** avec les bases voisines.
Deux types, jamais confondus :

| `kind` | Quand | Coordonnées |
| --- | --- | --- |
| `applied` | après le clic « Appliquer », une fois la déclaration `reference-change` (document 9, `reason=new_survey`) acceptée | toujours |
| `monitoring` | calcul automatique d'une journée écoulée (surveillance), si la Station est appairée | oui, sauf `retained=false` |

- **Jamais de RINEX**, jamais de mesures.
- **Le hub n'arrête pas la base, n'adopte rien, ne corrige rien.** Appliquer une position demande un clic.
- `kind=applied` n'est **jamais** envoyé quand PRIDE est en désaccord.

Propre au hub C et à la Station C.

## Envoyer — `POST /api/v1/station/computed-position`

Portée `reference:declare`. En-tête `Idempotency-Key` (UUID) obligatoire. Corps JSON, 16 Kio au plus,
**aucun autre champ**.

```json
{ "mountpoint": "CT01", "kind": "applied", "computation_id": "calc-1798500000-1a2b3c4d",
  "applied_at_utc": "2026-12-28T09:00:00Z", "retained": true, "point": "arp", "ref_frame": "ETRF2000",
  "ecef_m": [4231162.779, -332746.923, 4745130.681], "epoch_year": 2026.99,
  "observed_day": "2026-12-26", "duration_h": 24.0, "sigma_enu_m": [0.002, 0.002, 0.005],
  "products": "rapid", "verdict": "ok", "reasons": [],
  "pride": { "status": "agreed", "reason": null, "horizontal_m": 0.003, "up_m": 0.004 },
  "antenna": { "igs_type": "TRM57971.00", "radome": "NONE", "arp_height_m": 2.043 },
  "from_broadcast": null, "series": null, "software_version": "1.0.0" }
```

| Champ | Règle |
| --- | --- |
| `kind` | `applied` ou `monitoring` |
| `computation_id` | 1 à 64 lettres, chiffres, `.`, `_`, `-` ; unique par base |
| `applied_at_utc` | `applied` : obligatoire ; `monitoring` : `null` |
| `retained` | `false` : résultat non retenu (PRIDE en désaccord ou règle de la Station) ; `monitoring` seulement |
| `point` | `arp` |
| `ref_frame` | `ETRF2000` ou `ITRF2020` |
| `ecef_m`, `sigma_enu_m` | 3 nombres ; `null` si `retained=false`. `sigma_enu_m` est l'écart-type du moteur, pas une exactitude |
| `epoch_year` | date des mesures (sert à ramener à l'époque du contrôle) |
| `observed_day`, `duration_h` | jour UTC ; 12 à 24 |
| `products` | `rapid` ou `final` |
| `verdict`, `reasons` | `ok` ou `confirm` (`refuse` seulement avec `retained=false`) ; codes de la règle |
| `pride` | `status` : `agreed`, `not_checked` (avec `reason`), `disagreed` (`monitoring` seulement). Tant que le seuil du second calcul n'est pas éprouvé : `not_checked`, `reason` = `threshold_unproven`, `horizontal_m` et `up_m` gardés ; le hub dit « fait, sans avis » |
| `antenna` | l'« empreinte » : si elle change, les contrôles et la suite précédents ne valent plus |
| `from_broadcast` | `monitoring` : `{"horizontal_m","up_m"}`, écart à la position diffusée ; sinon `null` |
| `series` | `monitoring` : `{"days","state"}` avec `state` = `not_enough`, `stable` ou `moved_suspected` ; sinon `null` |

Réponse **201** : enveloppe des stations (document 4) plus `{"accepted": true, "check": "pending"}`.

| Code HTTP | `code` | Cas |
| --- | --- | --- |
| 400 | `invalid_json` | |
| 401 / 403 | codes du document 2, `scope_missing`, `payload_identity`, `https_required` | |
| 404 | `base_unknown` | base archivée ou effacée |
| 413 | `payload_too_large` | |
| 422 | `payload_fields`, `invalid_value` | champ inconnu, absent ou hors bornes |
| 422 | `idempotency_key_reused` | même clé, contenu différent (règle commune des écritures, document 6) |
| 429 | `rate_limited` | plus de 6 envois par jour pour la base ; `retry_after_s` |
| 503 | `unavailable` | |

Même clé et même contenu : même réponse, sans doublon. `computation_id` déjà connu de la base : 201, sans
doublon.

## Lire le contrôle — `GET /api/v1/station/computed-position`

Portée `status:read`. Le dernier `applied` de la base. **Aucune coordonnée.**

```json
{ "computation_id": "calc-1798500000-1a2b3c4d", "check": "agrees", "reason": null,
  "neighbours_used": 2, "horizontal_m": 0.006, "up_m": 0.011, "checked_at_utc": "2026-12-28T09:20:00Z" }
```

`check` : `pending`, `measured`, `agrees`, `disagrees`, `not_checkable`, `reference_mismatch`.
`pending` tant que la mesure n'est pas faite. `measured` : écarts mesurés avec les voisines, sans verdict
(`horizontal_m`, `up_m`, `neighbours_used`, `checked_at_utc`), réponse tant que les seuils ne sont pas
éprouvés. La Station traite toute valeur de `check` qu'elle ne connaît pas comme « pas de verdict », sans
erreur.
`reason` (avec `not_checkable`) : `no_neighbour`, `neighbour_unverified`, `frame_unsupported`, `too_far`.
Le contrôle a lieu 10 minutes après l'envoi au plus tôt, par tours : le moins récemment essayé d'abord, 50 par
tour au plus. `frame_unsupported` : repère non convertible, ou point de référence de la base autre que l'ARP. La réponse porte aussi l'enveloppe des stations
(document 4). Le fichier de seuils est donné au hub par `MH_SEUILS_SURVEILLANCE` (chemin absolu).

`reference_mismatch` : 10 minutes après l'envoi, la 1005 reçue diffère de plus de 1 cm de la position
envoyée. Rien reçu : `{"check": null}`.

## Règles du hub

1. Une voisine dont la position est elle-même douteuse ne juge pas.
2. Repère ou époque impossibles à convertir : `not_checkable`, jamais un faux désaccord.
3. `agrees` **ne lève jamais seul** l'attente NEAR : l'opérateur le voit et décide.
4. `disagrees` ou `series.state=moved_suspected` : « À surveiller » (orange) sur la base, seulement si le
   seuil correspondant est éprouvé (règle 6). Réutiliser
   l'alerte de déplacement existante (`watch:moved`, document 9) avec la source « calcul de la Station »,
   sans doubler une alerte ouverte par le réseau : **une seule alerte pour un même mouvement**, qu'il vienne
   de la Station ou des voisines. Un changement déclaré (`watch:declared`) la remplace. Entre 30 et 100 km,
   le hub ne désigne aucune base (protocole de la surveillance : classe non prouvée).
5. `verdict=confirm` et ses raisons sont montrés. `pride.status=not_checked` aussi (`threshold_unproven` : « fait, sans avis »).
6. Les seuils d'accord du hub sont fixés par le protocole (à part de ceux de PRIDE), dans un fichier de
   seuils. `agrees` et `disagrees` demandent `eprouve: true` ; l'orange venant de `moved_suspected` demande
   `mouvement_eprouve: true`. Fichier absent, illisible ou incomplet : rien n'est éprouvé. D'ici là le hub
   montre les écarts sans dire « d'accord » et n'ouvre aucune alerte ; la suite de la surveillance est
   montrée sans avis (« 7 jours suivis, sans avis ») tant que `mouvement_eprouve` est faux. `moved_suspected` ne change jamais
   l'état d'une base : ni quarantaine, ni retrait de NEAR, ni retour automatique.
7. Limites de la mesure entre bases, à traiter par le protocole **avant tout verdict sur la hauteur** :
   le calcul d'une ligne de base n'applique l'étalonnage des antennes (centre de phase) que si **les deux**
   antennes sont connues et présentes dans l'ANTEX. Sinon rien n'est corrigé, et l'écart en hauteur entre
   deux modèles peut atteindre plusieurs centimètres sans erreur de position ; de même quand le point d'une
   des deux bases n'est pas connu (hauteur ou centre de phase L1 manquant). La position envoyée est à
   l'ARP : une base dont le point de référence n'est pas l'ARP est `not_checkable`, `frame_unsupported`.

## Côté Station

- Rien n'est envoyé sans appairage.
- Ancien hub (404 sans code `base_unknown`, ou 405 sans code connu) : la page dit « votre hub ne reçoit
  pas encore la position calculée » ; au plus un essai par jour, sans alerte ; tout le reste marche.
- 429, 503, réseau : nouvel essai à délai croissant ; la clé d'idempotence ne change pas.

## Surveillance automatique (côté Station)

- **Allumée d'origine** dans la version publiée seulement après l'épreuve ; éteinte avant. Interrupteur dans
  la page. Station existante : allumée aussi après la mise à jour, avec un avis unique sur l'Accueil.
- Ne démarre que si tout est là : antenne étalonnée réglée, enregistrement en marche (la surveillance ne
  l'allume jamais), journée complète, place et mémoire. Sinon une phrase dans la carte, sans alerte.
- La suite des résultats est gardée sur la Station, bornée ; un changement d'antenne, de hauteur ou de
  récepteur la remet à zéro. Une journée isolée ne prouve rien : nombre de jours et seuils viennent du
  protocole.
- Plaques : comparaison en ETRF2000 en Europe. Hors d'Europe, en ITRF2020, le mouvement de la plaque
  (quelques centimètres par an) n'est pas un mouvement de la base : **règle à fixer au protocole** avant
  tout envoi de `moved_suspected` hors d'Europe ; d'ici là `not_enough`.
- Heure des téléchargements tirée au hasard et étalée ; 429 et 503 respectés, délai croissant ; fichiers
  réutilisables gardés en cache.

## Cas d'essai (hub)

1. Envoi `applied` valide → 201 ; rejoué avec la même clé → même réponse, une seule ligne.
2. Même clé, position différente → 422 `idempotency_key_reused`.
3. Champ en trop, `duration_h` de 11, `kind` inconnu, `retained=false` en `applied` → 422.
4. Jeton sans `reference:declare`, autre montage → 403.
5. Base simulée avec deux voisines sûres et un fichier de seuils éprouvé fourni par l'essai : position
   juste → `agrees` ; fausse de 10 cm → `disagrees`, alerte orange, aucune référence changée. Sans fichier :
   `measured`, aucune alerte.
6. Sans voisine → `not_checkable`, `no_neighbour` ; voisine douteuse → `neighbour_unverified`.
7. 1005 différente de la position envoyée, 10 min après → `reference_mismatch`.
8. `monitoring` avec `retained=false` : aucune coordonnée acceptée ni stockée.
9. NEAR : `agrees` ne change pas l'état d'attente.
10. Septième envoi du jour → 429.

## Cas d'essai (Station, faux hub)

404 ancien hub, 405, 429 puis 201, 503, coupure après envoi (rejeu avec la même clé), pas d'appairage
(aucune requête), PRIDE en désaccord (aucun `applied`).
