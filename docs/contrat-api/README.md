# Contrats entre le Hub et la Station

Chaque document décrit une partie de l’API. Les liens du tableau renvoient à la version de référence.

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
| 16 | [16-decipede.md](16-decipede.md) | stations Decipede, éteint d’origine (`HUB_DECIPEDE`) : le hub sert `config.json`, reçoit la télémétrie, publie le manifeste OTA ; jeton de réseau, appairage | — (4/11) | implémenté (tranche 1) |
| 17 | [17-mises-a-jour.md](17-mises-a-jour.md) | versions de la Station signées (Ed25519) et planifiées par lot et par heure ; la station lit, vérifie, bascule A/B, confirme ou revient en arrière ; deux signatures requises, HTTPS possible sans tunnel pour les versions compatibles | — (4/11) | implémenté (systemd et Docker) |
| 18 | [18-firmware-recepteurs.md](18-firmware-recepteurs.md) | firmware des récepteurs (Septentrio, Unicore) : dépôt sur le hub, manifeste signé, ordre par base et fenêtre ; la station vérifie, exécute hors chaîne (code 77) et rapporte ; double accord (`receiver_updates`, portée `receiver:update`) | — (4/11) | implémenté (doublures ; vrai récepteur : essai de banc à faire) |
| 19 | [19-agents-reseau.md](19-agents-reseau.md) | agents de la station (diagnostics sans IA externe) rendus dans la télémétrie, fonctions annoncées dans `status.features`, modes communs du réseau rendus aux stations (`/station/fleet-context`) ; le hub retient ses actions automatiques en mode commun | — (6/11) | implémenté |
| 20 | [20-appairage.md](20-appairage.md) | relier une Station et ses récepteurs au Hub | — | implémenté |
| 21 | [21-appairage-en-lot.md](21-appairage-en-lot.md) | relier plusieurs Stations | — | voir le contrat |
| 22 | [22-etat-moteur-reseau.md](22-etat-moteur-reseau.md) | état du moteur réseau dans le back-office | — | voir le contrat |
| 23 | [23-demande-moyenne.md](23-demande-moyenne.md) | la Station demande une nouvelle moyenne (levé de 24 h) ; l'opérateur accepte ou refuse, rien n'est lancé sans lui | — (17/12) | implémenté (hub C et Station C) |

Le [descriptif OpenAPI 3.1](openapi-station-v1.yaml) résume les échanges.
En cas de différence, le document numéroté fait foi.

## Sens des échanges et vérifications

La Station interroge le Hub. Le document 14 étudie une notification en sens inverse.
Les essais locaux utilisent les simulateurs et les flux du banc.

Le premier essai HTTPS du 2 novembre 2026 a validé la découverte et sept lectures
(état, générations, position, historique de position, conseils, métadonnées et événements).
Il ne portait ni sur le tunnel ni sur la continuité du service.
Les scripts `station-api-check.py`, `station-api-writes.py` et `station-interop.py`
couvrent aussi les échanges locaux et l’idempotence après une réponse perdue.

- **Identifiants.** Aucun secret demandé, copié ni enregistré : le hub ne conserve qu'une empreinte
  et une référence publique de jeton ; aucun secret dans les journaux ni les réponses.
- **Coordonnées.** Aucune coordonnée dans les réponses aux stations, seulement des écarts.
- **Précision.** Aucun verdict, score, PPP ou fixation du hub ne qualifie la précision d'une station
  (`accuracy_qualified: false`).
- **Temps.** UTC ISO 8601 à la milliseconde avec `Z`, suffixe `_utc`, `time_scale: "UTC"` dans chaque
  réponse ; aucun +18 s implicite ; toute valeur en temps GNSS est nommée comme telle et accompagnée
  du décalage utilisé (`gps_utc_offset_s`).
