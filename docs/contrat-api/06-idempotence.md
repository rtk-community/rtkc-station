# 6. Idempotence — proposition amendée et implémentée (revue du 1/11/2026)

**Objet.** Qu'une station qui réessaie après une coupure, sans savoir si sa requête a abouti, ne
produise jamais d'effet double, **même si le hub s'arrête brutalement** entre l'effet et la réponse
(exigence du complément « persistance et reprise », 1/11).

## Règles

- **GET** : sans effet de bord, rejouable sans condition.
- **Écritures de station** (`POST /station/telemetry`, `POST /station/reference-change`,
  `PUT /station/metadata`) : en-têtes obligatoires
  - `Idempotency-Key` : UUID ; une clé par **opération logique**, conservée par la station jusqu'à
    l'acquittement, jamais remplacée pour masquer une incertitude ;
  - `If-Match: "<source_generation>"` (document 4) : 412 `generation_mismatch` si la session a
    changé, 428 `if_match_required` s'il manque.
- **Déduplication durable** : le hub conserve, **dans PostgreSQL**, pour chaque (station, clé) : le
  type d'écriture, l'empreinte SHA-256 du corps et la réponse. La clé et l'effet sont écrits **dans
  la même transaction** : soit les deux existent, soit aucun. Conservation 7 jours, au moins 24 h
  garanties (`idempotency_retention_s: 86400` dans `/meta`).
  - même clé, même type, même corps : la réponse d'origine est rendue à l'identique, avec
    `Idempotent-Replayed: true`, sans nouvel effet ;
  - même clé, autre corps ou autre type : 422 `idempotency_key_reused`, non réessayable ;
  - même clé envoyée plusieurs fois en même temps : une seule est traitée, les autres attendent sa
    fin et reçoivent la réponse enregistrée ;
  - écriture refusée (400, 403, 412, 422…) : rien n'est enregistré, la clé reste libre.
- **Ordre des contrôles** (correction du 1/11 soir, défaut relevé indépendamment par un agent) :
  1. authentification, portée, format des en-têtes, corps et identité ;
  2. **clé déjà validée** pour cette station : sa réponse exacte est rendue, **quelles que soient
     les générations courantes** — un acquittement perdu reste récupérable après une reconnexion
     de la source ; ce n'est pas une nouvelle écriture ;
  3. clé nouvelle : préconditions (`If-Match`, `expected_reference_generation`) vérifiées **dans la
     transaction de l'effet, sous verrou** de la ligne de compteurs de la station : une génération
     ne peut pas changer entre le contrôle et l'effet.
  Essai : acquittement perdu, génération de source 1 → 2, rejeu → réponse enregistrée (pas 412) ;
  clé nouvelle avec l'ancienne génération → 412.
- **Acquittement** : toute écriture acceptée rend `"accepted": true` (202 pour les POST, 200 pour le
  PUT). Une réponse 2xx sans `accepted: true` n'est pas un acquittement : le client garde
  l'intention en attente (règle du client, que le hub respecte).
- **Télémétrie** : `sample_id` égale la clé `Idempotency-Key`.
- **Instance** : une restauration du hub change `hub_instance_id` (`deploy/restore.sh`) ; les clés
  enregistrées avant la sauvegarde restent valables dans la base restaurée, mais une station doit
  réconcilier ses intentions avec la nouvelle instance avant tout rejeu.

## Consultation sans effet d'une opération (complément du 1/11)

Le client refuse, à juste titre, de rejouer une ancienne écriture après un changement de
génération : un rejeu est un appel d'écriture, qui pourrait créer un effet si la clé n'avait pas
été enregistrée. Le hub offre donc une **consultation incapable de créer un effet** :

`GET /api/v1/station/operations/{Idempotency-Key}?kind=<type>&body_sha256=<SHA-256 du corps>&lookup_id=<id>`
(portée **`operations:read`**, station du jeton seulement, aucune précondition de génération ;
forme alignée sur le client du 1/11)

- opération enregistrée et conforme : 200 avec `key`, `kind`, `state: "committed"`,
  `source_generation` et `reference_generation` **au moment de l'effet**, `body_sha256`,
  `committed_at_utc`, `status_code`, `result` (la réponse d'origine), `lookup_id` (rendu tel quel),
  `hub_instance_id`, `stale_after_s: 30` ;
- paramètres facultatifs vérifiés s'ils sont présents : `kind`, `body_sha256`, `source_generation`
  (génération de l'intention d'origine) → 409 `operation_mismatch` ; `hub_instance_id` (instance
  connue de la station) → 409 `instance_mismatch` (réconciliation explicite) ;
- inconnue (jamais reçue, refusée, purgée après la rétention) : 404 `operation_unknown` ; le
  résultat reste alors **incertain** pour la station. Ce n'est **jamais une permission de
  renvoyer** : ni renvoi automatique, ni nouvelle clé ;
- opération enregistrée avant la migration 0019 (génération inconnue) : `state:
  "committed_unbound"`, `source_generation: null` ; elle ne peut pas être promue en acquittement
  lié à une intention (avec `source_generation` en paramètre : 409) ;
- `committed_at_utc` : heure de **début de la transaction** d'effet (`now()` de PostgreSQL), pas
  l'instant exact de la validation ; une opération non validée n'est jamais visible (la ligne n'est
  rendue que si sa réponse est enregistrée, donc validée) ;
- la consultation s'exécute dans une transaction **`READ ONLY`** : PostgreSQL refuserait toute
  écriture. « Sans effet » s'entend **sans effet métier** (registre, événements, déclarations,
  compteurs, télémétrie) : l'authentification du jeton met à jour `station_tokens.last_used_at`
  (au plus une fois par minute), comme pour toute route de station ;
- une instance différente (`hub_instance_id`) ne vaut pas confirmation : réconciliation explicite.

Remarque sur le rejeu : avec l'**ancienne** génération dans `If-Match`, un rejeu d'écriture ne peut
pas non plus créer d'effet (clé inconnue → 412 avant tout effet) ; mais la consultation le garantit
par construction, sans raisonnement sur l'ordre des contrôles.

## Côté station (copie PC d’un agent)

Journal privé et borné des intentions avant envoi, rejeu avec la même clé et le même corps, refus
d'un rejeu incertain après 23 h 55 (avant la fin de la fenêtre de 24 h du hub), réconciliation à 128
opérations en attente. Cinq scénarios de crash du client qualifiés sur PC.

## Côté hub

Implémenté le 1/11 (migration `0017_station_writes.sql`, `crates/hub/src/api/station.rs`) : table
`station_idempotency`, transaction unique clé + effet, rejeu marqué, refus des champs privés
(coordonnées, adresse IP, secrets), télémétrie, déclaration de référence (enregistrée, jamais
appliquée), métadonnées (révision +1 par opération).

## Essais

`scripts/station-api-writes.py` dans `scripts/e2e.sh` : acceptation, consultation sans effet
(200 / 409 / 404, y compris après changement de génération), rejeu identique, clé
réutilisée (422), If-Match périmé (412) ou absent (428), champ privé (422), huit envois simultanés de
la même clé (un traité, sept rejoués), déclaration et métadonnées. Puis **réponse perdue et hub tué
par `kill -9`** : après redémarrage, le rejeu rend la réponse enregistrée et la base ne contient
qu'**un seul effet** (compté en SQL).

`scripts/station-crash-qualif.sh` (scénarios d’un agent contre le vrai hub et PostgreSQL) : `kill -9`
avant validation, après validation avant réponse et après réponse (point d'arrêt
`HUB_STATION_FAULT`, sans effet en production), un seul effet et un seul événement après reprise,
identité conservée ; concurrence ; acquittement perdu après changement de génération ; purge (410) ;
restauration (nouvelle instance, 409 `cursor_ahead`).

Pas encore couvert : coupure électrique du Pi, panne de disque (hors de portée d'un essai logiciel).
