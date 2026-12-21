# 23 — Demande de nouvelle moyenne par la Station (avec l'accord de l'opérateur)

**Objet.** Décision du propriétaire (17/12/2026) : « oui avec accord de l'opérateur, ça permet de
savoir que l'antenne va être modifiée ou déplacée ». La Station peut **demander** au hub une
nouvelle moyenne de sa position (le levé ordinaire de 24 h, `POST /api/v1/bases/{mp}/surveys`). Le
hub **ne lance rien tout seul** : la demande apparaît à l'opérateur (alertes, fiche de la base), qui
l'accepte (le levé part comme s'il l'avait demandé lui-même) ou la refuse, avec un motif
facultatif. La demande sert aussi d'annonce : l'antenne va être, ou a été, modifiée ou déplacée.

Propre au hub C et à la Station C (le hub Rust répond 404 à ces routes ; il crée la table
`base_survey_requests`, migration 0162, mais n'y écrit jamais).

## 23.1 Principes

- **Rien sans clic de l'opérateur.** La demande ne lance aucun levé, aucun téléchargement de
  produits. Seul `POST /api/v1/survey-requests/{id}/accept`, appelé par un opérateur ou un
  administrateur connecté (jamais un compte IA), lance le levé.
- **Une seule demande en attente par base.** Une nouvelle demande remplace celle qui attend
  encore (état `replaced`) ; le remplacement est noté au journal de modération.
- **Débit.** En plus du quota général des jetons de station (document 2), **3 demandes par heure
  glissante et par base** au plus ; au-delà : 429.
- **Pas de coordonnée, pas d'identité de l'opérateur.** La réponse à la Station ne contient ni
  position ni nom de compte : seulement l'état, les dates et le motif du refus.
- **Journal.** Chaque étape (création, remplacement, acceptation, refus) est notée au journal de
  modération (`moderation_log`, cible : la base) et, s'il est activé, au journal des bases ; une
  alerte `warning` de clé `survey-request:<id>` reste ouverte tant que la demande attend.

## 23.2 Côté Station (jeton `st1.`, documents 2, 5 et 13)

### Demander — `POST /api/v1/station/survey-request`

Portée **`reference:declare`** (celle des déclarations de référence, déjà donnée par l'appairage,
document 20). Corps JSON (16 Kio au plus) :

```json
{ "mountpoint": "QVNT", "reason": "antenna_moved", "comment": "mât déplacé de 2 m vers le nord" }
```

| Champ | Obligatoire | Valeurs |
| --- | --- | --- |
| `mountpoint` | oui | la base du jeton (sinon 403 `payload_identity`) |
| `reason` | oui | liste fermée : `antenna_moved` (antenne déplacée), `antenna_replaced` (antenne changée), `receiver_replaced` (récepteur changé), `other` (autre) |
| `comment` | non | texte court : 280 octets UTF-8 au plus, une ligne, sans caractère de commande ; `null`, vide ou blanc = absent |

Aucun autre champ. Pas d'`Idempotency-Key` : une demande répétée (réponse perdue) remplace la
précédente, ce qui est noté au journal ; le débit borne les répétitions.

Réponse **201** : enveloppe des stations (document 4 : `api_version`, `mountpoint`,
`hub_instance_id`, `time_scale`) plus

```json
{ "request": { "id": 12, "state": "pending", "reason": "antenna_moved",
               "comment": "mât déplacé de 2 m vers le nord",
               "requested_at_utc": "2026-12-17T10:12:03.120Z", "decided_at_utc": null,
               "refusal_reason": null, "survey_id": null },
  "replaced": 11 }
```

`replaced` : numéro de la demande remplacée, ou `null`.

Erreurs (format du document 5, `{error, code, retryable, retry_after_s, request_id}`) :

| Code HTTP | `code` | Cas |
| --- | --- | --- |
| 400 | `invalid_json` | corps illisible ou pas un objet |
| 401 | `token_missing`, `token_format`, `token_unknown`, `token_revoked`, `token_expired`, `token_in_url` | jeton (document 2) |
| 403 | `https_required` | HTTP en clair hors de la boucle locale (document 13) |
| 403 | `scope_missing` | portée `reference:declare` absente du jeton |
| 403 | `payload_identity` | `mountpoint` absent ou différent de la base du jeton |
| 404 | `base_unknown` | base archivée ou effacée |
| 413 | `payload_too_large` | corps de plus de 16 Kio |
| 422 | `payload_fields` | champ inconnu |
| 422 | `invalid_reason` | `reason` absent ou hors de la liste |
| 422 | `invalid_comment` | `comment` pas une chaîne, trop long, sur plusieurs lignes ou avec un caractère de commande |
| 429 | `rate_limited` | plus de 3 demandes dans l'heure pour cette base ; `retry_after_s` : secondes avant la prochaine possible |
| 429 | `quota_exceeded` | quota général du jeton (document 2) |
| 503 | `unavailable` | base de données injoignable |

### Lire l'état — `GET /api/v1/station/survey-request`

Portée **`status:read`**. Réponse **200** : enveloppe plus `{"request": {…}}` (la demande la plus
récente de la base, même forme qu'au-dessus) ou `{"request": null}` si la base n'en a jamais fait.

| `state` | Sens |
| --- | --- |
| `pending` | en attente de l'opérateur |
| `accepted` | acceptée : le levé `survey_id` est lancé (sa suite se lit sur le hub, pas ici) |
| `refused` | refusée ; `refusal_reason` : motif écrit par l'opérateur, ou `null` |
| `replaced` | remplacée par une demande plus récente (n'apparaît que si celle-ci a été effacée) |

`decided_at_utc` : date de l'acceptation ou du refus (UTC, milliseconde, `Z`), `null` sinon.

## 23.3 Côté opérateur (session du hub)

| Route | Qui | Effet |
| --- | --- | --- |
| `GET /api/v1/bases/{mp}/survey-requests` | équipe, ou propriétaire de la base | `{"mountpoint", "requests": [...]}` : 20 dernières demandes, la plus récente d'abord ; chaque demande a en plus `mountpoint`, `token_id` et `decided_by` (nom du compte) |
| `POST /api/v1/survey-requests/{id}/accept` | opérateur ou administrateur, jamais un compte IA | lance le levé de 24 h de la base (mêmes règles que `POST /api/v1/bases/{mp}/surveys` ; `created_by` : le compte de l'opérateur) et marque la demande `accepted` dans la même transaction ; 200 `{"request": {…}, "survey_id": n}` |
| `POST /api/v1/survey-requests/{id}/refuse` | opérateur ou administrateur, jamais un compte IA | corps facultatif `{"reason": "…"}` (500 octets UTF-8 au plus, sans caractère de commande sauf le saut de ligne et la tabulation) ; 200 `{"request": {…}}` |

Erreurs (format ordinaire de l'API du hub) : 401 sans session ; 403 lecteur, propriétaire (pour
accepter ou refuser) ou compte IA ; 404 demande ou base inconnue ; 400 motif de refus refusé ;
409 demande déjà traitée (acceptée, refusée ou remplacée) ; 409 « un levé de … est déjà en cours »
(la demande reste en attente : l'opérateur peut la refuser ou attendre la fin du levé).

## 23.4 Station C

La page **État › Position** de la Station porte le bouton « Demander une nouvelle moyenne au hub ».
Il ouvre une petite fenêtre (motif dans la liste fermée, commentaire facultatif), envoie la demande
par la liaison au hub de la chaîne affichée, puis montre l'état (en attente, acceptée, refusée avec
son motif). Sans hub relié à cette chaîne, le bouton est éteint et la raison est écrite. Routes de
la Station (session de la page, même origine) : `GET /api/vigie/hub/moyenne` (état connu de chaque
liaison ; relu auprès du hub au plus toutes les 20 s, seulement quand la page le demande) et
`POST /api/vigie/hub/moyenne` (`{"pipeline", "reason", "comment"}`).
