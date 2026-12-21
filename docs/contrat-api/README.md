# Contrat d'API stations — propositions séparées (18 documents)

Réponse à la demande (relayée le 31/10/2026 au soir) : « proposer séparément le contrat API
versionné, l'authentification, la santé/fraîcheur des flux, les identités/générations, les erreurs
JSON, l'idempotence et les règles de reconnexion. Aucun appel à ces API ne sera ajouté à RTKBase
avant revue et essais locaux. » Revue reçue le 1/11/2026 ; documents amendés le même jour
et routes de lecture implémentées sur le hub de test (serveur d’essai, pi-essai).

Chaque point est un document autonome, relisible et acceptable **indépendamment** des autres.

| N° | Document | En une ligne | Revue (1/11) | Hub |
| --- | --- | --- | --- | --- |
| 1 | [01-version.md](01-version.md) | `/api/v1/station/…`, `Api-Version`, `GET /api/v1/meta` | accepté | implémenté |
| 2 | [02-authentification.md](02-authentification.md) | jeton `st1.<token_id>.<secret>`, portées, empreinte argon2 | accepté, amendé (HTTPS même dans le VPN) | jetons implémentés ; HTTPS : document 13 |
| 3 | [03-sante-fraicheur.md](03-sante-fraicheur.md) | `GET /station/status` daté, numéroté, sans coordonnée | accepté ; `seq` égal = contenu identique | implémenté (état figé par fenêtre) |
| 4 | [04-identites-generations.md](04-identites-generations.md) | `hub_instance_id`, `source_generation`, `reference_generation` séparés | amendé | implémenté |
| 5 | [05-erreurs-json.md](05-erreurs-json.md) | erreurs JSON `{error, code, retryable, retry_after_s, request_id}` | accepté | implémenté (routes de station) |
| 6 | [06-idempotence.md](06-idempotence.md) | `Idempotency-Key`, `If-Match` sur la génération de source | accepté avec précisions | implémenté (durable, essai `kill -9`) |
| 7 | [07-reconnexion.md](07-reconnexion.md) | minimums prioritaires sur la gigue, cadences convenues | amendé | durées de validité implémentées |
| 8 | [08-diagnostic-station.md](08-diagnostic-station.md) | télémétrie facultative, `sample_id` UUID, sans IP | facultatif, envoi explicite | réception implémentée |
| 9 | [09-controle-position.md](09-controle-position.md) | verdict réseau, écarts, repère et incertitude qualifiés | lecture acceptée ; déclaration facultative | implémenté (déclaration jamais appliquée) |
| 10 | [10-conseils-flux.md](10-conseils-flux.md) | constats codés, informatifs seulement | informatif | implémenté (6 codes) |
| 11 | [11-evenements.md](11-evenements.md) | événements contigus en lecture longue, rétention du curseur | accepté | implémenté |
| 12 | [12-metadonnees-station.md](12-metadonnees-station.md) | antenne et récepteur déclarés, hauteur et signes définis | facultatif | implémenté |
| 13 | [13-transport.md](13-transport.md) | HTTPS vérifié avec une AC propre au hub, adresse numérique | `cafile` qualifié côté client | **implémenté** (8443, AC du hub, refus HTTP) |
| 14 | [14-notification-entrante.md](14-notification-entrante.md) | option : signal d'invalidation du hub vers la station | lecture longue suffisante pour ce lot | non implémenté (volontairement) |
| 15 | [15-rapports-erreur.md](15-rapports-erreur.md) | rapports d'erreur des stations, rovers et applications, et erreurs du hub, expurgés et regroupés ; export pour correction | — | **implémenté** (2/11) |
| 16 | [16-decipede.md](16-decipede.md) | stations Decipede (firmware RP2350 + UM980) : le hub sert `config.json`, reçoit la télémétrie, publie le manifeste OTA ; jeton de réseau, appairage | — (4/11) | implémenté (tranche 1) |
| 17 | [17-mises-a-jour.md](17-mises-a-jour.md) | versions de la Station signées (Ed25519) et planifiées par lot et par heure ; la station lit, vérifie, bascule A/B, confirme ou revient en arrière ; par le tunnel seulement | — (4/11) | implémenté (systemd et Docker) |
| 18 | [18-firmware-recepteurs.md](18-firmware-recepteurs.md) | firmware des récepteurs (Septentrio, Unicore) : dépôt sur le hub, manifeste signé, ordre par base et fenêtre ; la station vérifie, exécute hors chaîne (code 77) et rapporte ; double accord (`receiver_updates`, portée `receiver:update`) | — (4/11) | implémenté (doublures ; vrai récepteur : essai de banc à faire) |
| 19 | [19-agents-reseau.md](19-agents-reseau.md) | agents de la station (diagnostics sans IA externe) rendus dans la télémétrie, fonctions annoncées dans `status.features`, modes communs du réseau rendus aux stations (`/station/fleet-context`) ; le hub retient ses actions automatiques en mode commun | — (6/11) | implémenté |
| 23 | [23-demande-moyenne.md](23-demande-moyenne.md) | la Station demande une nouvelle moyenne (levé de 24 h) ; l'opérateur accepte ou refuse, rien n'est lancé sans lui | — (17/12) | implémenté (hub C et Station C) |

Résumé machine : [openapi-station-v1.yaml](openapi-station-v1.yaml) (OpenAPI 3.1, validé ; les
documents font foi). Ancien
document unique (résumé historique, resté dans le dépôt du hub) : `docs/contrat-api-stations-v1.md`.

## Statut et conditions

- **Premier essai réel (2/11/2026, 3 h 30)** : client canonique d’un agent (`station_ui/hub_client.py`
  du pack du 2/11), depuis un PC sous WSL, vers le **vrai hub du serveur d’essai** en HTTPS sur le réseau local
  (`https://192.0.2.8:8443`), base EXA2, jeton `status:read` remis par fichier
  (`scripts/station-raccordement.sh`), AC vérifiée (empreinte, ici fictive `AA:BB:CC:DD…`, confirmée par le
  propriétaire) : découverte et 7 lectures **réussies** (status, generations, position_check,
  position_history, advice, metadata, events) ; `ready=true`, `blocked=false`,
  `remote_actions_enabled=false`. Sans VPN, sans écriture, sans consultation d'ACK. Limites
  (un agent) : essai ponctuel depuis un PC ; intégration dans RTKBase sur le Pi et service permanent
  non réalisés ; les états de l'API ne prouvent aucune précision GNSS. Chemin par le tunnel : après
  la campagne.

- **Sens d'appel.** La station interroge, le hub répond. Le document 14 étudie une notification du
  hub vers la station, sans données ni commande ; rien n'est ouvert.
- **Implémenté sur le hub** (1/11) : lectures des documents 1, 3, 4, 9, 10, 11 et 12 ; écritures
  des documents 6, 8, 9 et 12 avec idempotence durable ; émission et révocation des jetons ; message
  de l'opérateur. Vérifié par `scripts/station-api-check.py` et `scripts/station-api-writes.py` dans
  `scripts/e2e.sh` (dont réponse perdue + `kill -9` du hub : un seul effet), et par le client de
  un agent en boucle locale et en HTTPS (`scripts/station-interop.py`). HTTPS (13) implémenté ; 14
  écarté pour ce lot (la lecture longue suffit, accord).
- **Essais locaux.** Sur PC (un agent) et sur le hub de test serveur d’essai uniquement, avec le simulateur et les
  flux du banc ; jamais sur le poste d’essai, jamais pendant la campagne PPP protégée (fin le 6/11/2026 à
  13:20:56 UTC).
- **Identifiants.** Aucun secret demandé, copié ni enregistré : le hub ne conserve qu'une empreinte
  et une référence publique de jeton ; aucun secret dans les journaux ni les réponses.
- **Coordonnées.** Aucune coordonnée dans les réponses aux stations, seulement des écarts.
- **Précision.** Aucun verdict, score, PPP ou fixation du hub ne qualifie la précision d'une station
  (`accuracy_qualified: false`).
- **Temps.** UTC ISO 8601 à la milliseconde avec `Z`, suffixe `_utc`, `time_scale: "UTC"` dans chaque
  réponse ; aucun +18 s implicite ; toute valeur en temps GNSS est nommée comme telle et accompagnée
  du décalage utilisé (`gps_utc_offset_s`).
