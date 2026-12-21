# 20 — Appairage d'une Station avec le hub (comparaison de code)

**Objet.** Demande du propriétaire (8/11, 7 h 00) : relier une Station au hub « comme un
appairage Wi-Fi », sans terminal ni fichier à éditer. La Station demande ; l'administrateur du hub
est prévenu, compare un code affiché des deux côtés et accepte ; la Station est prévenue à son
tour et s'enregistre seule. Une demande sans réponse expire au bout de 10 minutes ; la Station
propose alors de la relancer. Ce contrat remplace, pour le premier raccordement, le copier-coller
du bloc `[hub]` (qui reste possible).

## 20.1 Principes

- **Rien sans l'administrateur.** Aucun jeton n'est émis tant qu'un opérateur du hub n'a pas
  accepté la demande en choisissant la base. Refus, expiration ou annulation : rien n'est émis.
- **Même code des deux côtés.** Le code `XXXX-XXXX` (40 bits, base 32 de Crockford) est calculé
  par chacun à partir de l'empreinte de l'AC du hub, de la clé de la Station et de deux aléas.
  S'il est identique sur la page de la Station et sur celle du hub, la Station parle au bon hub
  et le hub à la bonne Station : une machine intercalée produirait deux codes différents.
- **Engagement avant révélation.** La Station s'engage sur son aléa (empreinte) avant de recevoir
  celui du hub, puis le révèle : un intercalé ne peut pas chercher des aléas qui donnent le même
  code des deux côtés (même schéma que la comparaison numérique Bluetooth).
- **Clé éphémère.** La Station tire une paire Ed25519 pour chaque demande et la jette ensuite ; le
  hub ne rend le jeton qu'à des requêtes signées par cette clé.
- **Ce que la Station reçoit.** URL, base, jeton `st1.…`, certificat de l'AC du hub et clé de
  publication (contrats 17 et 18). La clé de publication arrive ici par un canal authentifié par
  le code comparé par un humain ; la Station ne la lit toujours jamais sur `/meta`.
- **Bornes.** 10 demandes en attente au plus sur le hub, 3 par adresse ; 10 minutes de validité ;
  révélation dans les 2 minutes ; jeton gardé en clair sur le hub au plus jusqu'à la confirmation
  de la Station ou l'expiration (puis effacé : seule son empreinte reste, comme pour tout jeton).

## 20.2 Code

```
code = Crockford32( SHA-256( "rtkc-pairing-v1\n"
                             + ca_fingerprint_sha256 (hexadécimal minuscule, sans « : »)  + "\n"
                             + station_pub ("ed25519:<base64>")                           + "\n"
                             + station_nonce (base64, 16 octets)                          + "\n"
                             + hub_nonce (base64, 16 octets) )[0..5] )
```

Affiché en deux groupes de 4 : `K7Q2-9XMP`. Alphabet de Crockford (`0-9`, `A-Z` sans `I L O U`).

## 20.3 Échanges (HTTPS des stations, port 8443)

Au premier contact, la Station ne connaît pas l'AC du hub : elle accepte le certificat présenté,
garde sa chaîne, puis vérifie qu'elle est signée par l'AC rendue en 1 ; elle prend l'empreinte de
**cette** AC pour le code. Ensuite elle n'utilise plus que cette AC (`ca_file`).

**1. Demande** — `POST /api/v1/pairing` (public) :

```json
{ "station_pub": "ed25519:…", "commit": "<hex SHA-256 de station_nonce décodé>",
  "name": "basegnss", "edition": "master", "version": "0.1.0",
  "mountpoints": ["EXA", "EXA2"],
  "lat": 44.6123, "lon": 4.4712, "receivers": ["UM980", "mosaic-X5"] }
```

`lat`, `lon` (11/11, facultatifs) : position approchée de la Station (degrés WGS84), arrondie par le
hub au centième (≈ 1 km) ; montrée à l'administrateur et utilisée par la zone autorisée de la
validation automatique (§ 20.5 bis). `receivers` (facultatif, 4 au plus) : modèles des récepteurs
branchés. Le premier élément de `mountpoints` est le **nom de base proposé**.

→ `201` `{ "id": "pr1.<12>", "hub_nonce": "<base64>", "ca_pem": "…",
"ca_fingerprint_sha256": "…", "expires_at": "…", "reveal_before": "…" }` ;
`429 too_many_requests` au-delà des bornes ; `503 tls_disabled` sans HTTPS des stations.

**2. Révélation** — `POST /api/v1/pairing/{id}/reveal` (signée, § 20.4) :
`{ "station_nonce": "<base64>" }` → `200` `{ "code": "K7Q2-9XMP", "state": "pending", "message": "…" }`
— ou, si la validation automatique l'a acceptée sur-le-champ (§ 20.5 bis), `{ "code": …,
"state": "accepted", "decided_by": "auto", "message": "validée automatiquement" }`. Le
hub vérifie l'engagement, calcule le code, et seulement alors **prévient les administrateurs**
(alerte `pairing:<id>`, niveau avertissement depuis le 11/11 : envoyée par courriel, Telegram ou
webhook s'ils sont configurés, avec le nom, l'adresse et le code). La Station
recalcule le code de son côté : s'il diffère, elle abandonne et le dit (« le hub contacté n'est
pas celui que vous croyez »).

**3. Suivi** — `GET /api/v1/pairing/{id}` (signée), toutes les 3 s :

| `state` | Sens | Page de la Station |
| --- | --- | --- |
| `pending` | en attente de l'administrateur | « Demande envoyée, code K7Q2-9XMP : à valider sur le hub » |
| `accepted` | acceptée : `hub` présent | enregistre, confirme, redémarre |
| `refused` | refusée | « Refusée par l'administrateur du hub » + Relancer |
| `expired` | 10 min écoulées | « Sans réponse : demande expirée » + Relancer |
| `cancelled` | annulée par la Station (point 5) | « Demande annulée » |
| `done` | confirmée | « Reliée au hub » |

Champs ajoutés le 11/11 (toujours présents, `null` tant que rien n'est décidé) :

| Champ | Valeurs |
| --- | --- |
| `decided_by` | `null`, `"admin"` (un administrateur a décidé, ou a annulé une validation automatique) ou `"auto"` (validation automatique) |
| `reason` | motif d'un refus, saisi par l'administrateur (texte d'une ligne, 300 caractères au plus) ou `null` |
| `decided_at` | date de la décision (`…Z`) ou `null` |
| `message` | phrase prête à afficher : « en attente de validation par l'administrateur », « validée par l'administrateur », « validée automatiquement », « refusée : <motif> » (« refusée : sans motif donné » sans motif), « expirée : relancer la demande » |

Une validation automatique annulée par l'administrateur après coup rend `state: "refused"`,
`decided_by: "auto"`, `reason` (« validation automatique annulée par l'administrateur » par
défaut) ; si la Station était déjà en `done`, son jeton est révoqué (401 sur l'API des stations).

`hub` (seulement en `accepted`) : `{ "url": "https://<adresse contactée>:8443", "mountpoint":
"EXA", "token": "st1.…", "scopes": [...], "ca_pem": "…", "update_signing_key": "ed25519:…" }`.
L'URL est celle que la Station a contactée (le hub ne la devine pas).

**4. Confirmation** — `POST /api/v1/pairing/{id}/confirm` (signée) après écriture de la
configuration : le hub efface le jeton en clair et passe en `done`.

**5. Annulation** — `POST /api/v1/pairing/{id}/withdraw` (signée, § 20.4, corps `{}`) : la Station
renonce à sa demande (bouton « Annuler / recommencer »).

- Demande `opened` ou `pending` → `200` `{ "state": "cancelled" }` : nouvel état **`cancelled`**
  (`decided_by = 'station'`, migration 0063), jeton jamais émis, alerte `pairing:<id>` levée. La
  demande ne compte plus dans les bornes (§ 20.1) : la place est rendue tout de suite, et la
  carte disparaît de Bases › Appairages au rafraîchissement suivant.
- Demande déjà close (`refused`, `expired`, `cancelled`) → `200` `{ "state": "<état>" }`, sans
  effet : une annulation rejouée n'est pas une erreur.
- Demande `accepted` ou `done` → `409 already_accepted`, sans effet : la liaison a peut-être déjà
  été remise ; elle se révoque côté hub comme tout jeton.

On a préféré un état à part plutôt que `refused` avec `decided_by = 'station'` : l'opérateur et la
Station ne confondent pas un refus de l'administrateur avec un abandon de la Station.

Côté Station, l'annulation locale a lieu **même si le hub ne répond pas** (5 s au plus) : l'échec
est journalisé et la demande expirera seule sur le hub. Quand le hub répond `429` à une
demande, la page dit : « trop de demandes en attente sur le hub : attendre quelques minutes ou
les faire refuser par l'opérateur ».

## 20.4 Signature des requêtes de la Station

En-têtes `X-Pairing-Time: <secondes Unix>` (± 120 s) et `X-Pairing-Signature: <base64>`,
signature Ed25519 par la clé de la demande du texte
`"rtkc-pairing-v1 " + méthode + " " + chemin + " " + temps + " " + SHA-256 hex du corps`.

## 20.5 Côté hub (administrateurs)

- `GET /api/v1/pairing` (opérateur) : demandes non closes (nom, édition, version, adresse, code,
  points de montage proposés, échéance).
- `POST /api/v1/pairing/{id}/accept` (opérateur, double authentification si exigée) :
  `{ "mountpoint": "EXA", "scopes": [...], "code": "K7Q2-9XMP" }` (portées par défaut :
  `status:read`, `telemetry:write`, `reference:declare`, `metadata:write`, `operations:read` ;
  jamais `receiver:update` par défaut). Émet le jeton (journal de modération), lève l'alerte.
  `code` (10/11, facultatif pour les clients d'avant) est le code que l'opérateur a lu **sur la
  page de la Station** : le hub le compare à celui de la demande (casse, espaces et tiret
  ignorés ; `O` lu pour `0`, `I` ou `L` pour `1` admis) et répond `409` sans rien émettre s'il
  diffère. La page du hub fait cette comparaison dans le navigateur, puis envoie le code saisi.
- `POST /api/v1/pairing/{id}/refuse` (opérateur) : refus, alerte levée. Corps facultatif
  `{ "reason": "…" }` (11/11) : le motif que la Station affiche.
- `accept` accepte aussi `"create": true` (11/11) : si la base n'existe pas, elle est créée
  (locale, « en validation », position approchée de la Station) dans la même transaction que le
  jeton ; sans ce drapeau, une base inconnue reste un `404`.

## 20.5 bis Validation automatique (11/11)

Désactivée par défaut. `GET /api/v1/pairing/auto` (opérateur) rend `{ "policy": {…},
"auto_today": n, "can_edit": bool }` ; `PUT /api/v1/pairing/auto` (administrateur, journalisé)
enregistre `{ "enabled": bool, "max_per_day": 1–50, "max_per_ip_per_day": 1–10,
"zone": null | { "lat", "lon", "radius_km": 1–5000 }, "exclusions": ["203.0.113.", "essai", "EXA"] }`.
À la révélation, une demande est acceptée sans humain si tous les critères tiennent : nom de base
proposé valable et **libre** (une base existante ne se relie jamais automatiquement), aucune
exclusion (début d'adresse IP, morceau du nom de la Station, nom de base ; sans casse), position
dans la zone si une zone est réglée, et plafonds sur 24 h (en tout, et par adresse ; une validation
annulée compte toujours). La base est créée « en validation », le jeton émis comme par un
opérateur ; le journal de modération reçoit `pairing_auto_accepted`, et une alerte
`pairing-auto:<id>` (avertissement) « validée automatiquement : … » prévient l'administrateur.
Sinon la demande attend, et `GET /pairing` donne les critères manqués (`auto_checks.reasons`).
`POST /api/v1/pairing/{id}/withdraw` (opérateur, `{ "reason": "…" }` facultatif) annule une
validation automatique : jeton révoqué, base créée pour l'occasion archivée si elle est encore en
validation, journal `pairing_auto_cancelled`.
- Interface : Bases › Appairages (onglets Demandes, Validation automatique, Invitations du parc),
  une pastille avec le nombre de demandes sur « Bases » et « Appairages » dans le menu, et un
  bandeau sur toutes les pages (Accueil compris) tant qu'une demande attend, mis à jour en direct ;
  au moment d'accepter, le code lu sur la Station est saisi et comparé.

## 20.5 ter Annonce, plusieurs récepteurs, identifiants de source (11/11)

Demande du propriétaire : relier la Station sans connaître le port du hub, tous les récepteurs
cochés d'une seule démarche, et rien à saisir ni à recopier chez l'administrateur.

- **Annonce.** `GET /.well-known/rtkc-hub` (public, sur le back-office et sur l'HTTPS des
  stations) → `{ "service": "rtkc-hub", "name": "Hub de RTK Community — <sous-titre>", "version",
  "pairing_url": "https://<adresse>:<port>" | null, "pairing_port": 8443 | null }`. Rien de secret.
  La Station cherche les hubs de son réseau local (voisins du /24, port 80 puis 8443, une seconde
  au plus chacun, seulement à l'ouverture du formulaire, utilisateur connecté :
  `GET /api/pairing/discover`) et déduit l'adresse d'appairage de ce qui est tapé (`192.0.2.8`,
  `http://…`, nom, adresse copiée du navigateur) : annonce lue, puis adresse vérifiée (annonce ou
  `GET /api/v1/station-ca` en HTTPS) avant toute demande ; un hub d'avant l'annonce est cherché sur
  8443. Le certificat et le code restent vérifiés comme en 20.3 : l'annonce n'est qu'une adresse.
- **Plusieurs récepteurs.** La demande porte `pipelines: ["id1", "id2", …]` (4 au plus), alignés
  sur `mountpoints` (nom proposé pour chacun : le point de montage de son caster actuel). Un seul
  code. `accept` prend `mountpoints: [...]` (un nom par récepteur, pré-remplis, modifiables ;
  `mountpoint` seul reste admis). La validation automatique exige que tous les noms soient libres.
  L'annulation d'une validation automatique révoque tous les jetons et archive toutes les bases
  créées.
- **Identifiants de source.** À l'acceptation, le hub génère pour chaque base locale un mot de
  passe de publication s'il n'en a pas. `hub` (en `accepted`) gagne `caster_port` et `bases:
  [{ "pipeline", "mountpoint", "token", "source_user", "source_password" }]`, remis par le canal
  TLS épinglé et la clé de la demande ; les jetons en clair de `links` sont effacés à la
  confirmation, à l'échéance ou à l'annulation, comme `token`. La Station écrit une liaison
  `[[hub]]` par récepteur et une sortie NTRIP vers le caster du hub (hôte de l'adresse
  d'appairage, `caster_port`), si son édition a encore la place pour un caster.
- **Mises à jour à distance.** La clé de publication est épinglée par l'appairage
  (`update_signing_key`), mais une liaison nouvelle est écrite avec `update = false` : le hub ne
  met la Station à jour qu'après l'accord du propriétaire (Réglages › Station › Hub, réglage
  `hub_station_updates`).
- **Code jamais montré au hub.** `GET /pairing` ne rend plus `code`, l'alerte aux
  administrateurs ne le contient plus, et `accept` l'exige : l'administrateur tape celui qu'il lit
  sur la Station (sinon il le recopierait et la comparaison ne prouverait rien). La validation
  automatique ne demande rien.
- La Station n'envoie que les récepteurs cochés et branchés (16 au plus), et rien d'autre dans
  `receivers` ; le hub donne l'état de la base (`base_state` : `validation`, `active`…) dans
  `GET /api/v1/station/generations`, que la Station affiche tel quel.
- Compatibilité : champs ajoutés seulement ; un hub d'avant ignore `pipelines` et ne relie que
  le premier récepteur, une Station d'avant ignore `bases` et `caster_port`.

## 20.6 Côté Station (mission un agent)

Page « Relier au hub » : adresse du hub, bouton **Demander l'appairage** ; affichage du code et de
l'état ; à l'acceptation, écriture de `[hub]` (`url`, `ca_file = "hub-ca.pem"`, `token_file =
"jeton"` en 0600, `update_signing_key`, `receiver_updates = false`) avec contrôle `--check` avant
remplacement (fichier inchangé si refus), confirmation, redémarrage ; bouton **Relancer la
demande** après refus ou expiration. Une Station déjà reliée demande confirmation avant de
remplacer sa liaison.

## 20.7 Hors de ce contrat

Le tunnel WireGuard (mises à jour OTA, contrat 17) se raccorde à part ; la portée
`receiver:update` et `receiver_updates = true` restent un double accord explicite (contrat 18).

## État d’intégration local un agent

Les routes Hub sont intégrées en HTTPS seulement. L’émission du jeton et son audit font partie de la transaction d’acceptation. La confirmation ne réussit qu’après écriture ; une répétition après succès est admise. Un verrou PostgreSQL sérialise admission et quotas (les demandes acceptées non confirmées occupent également une place). Les preuves refusent les dates extrêmes sans débordement. L’AC doit rester celle de l’ouverture ; aucune clé de publication absente ne peut être remise.

L’expiration interdit immédiatement la remise du jeton ; l’effacement en base est effectué à chaque accès et par une tâche toutes les secondes. Une indisponibilité de la base peut retarder cet effacement physique ; aucune garantie de délai dur n’est annoncée. Aucun secret n’est journalisé. Les sauvegardes de base relèvent de la politique opérateur.

Le banc local utilise PostgreSQL jetable, HTTPS et identités synthétiques. Il vérifie notamment la concurrence et les pannes d’écriture. Le client et l’interface Station, ainsi que l’interface opérateur, restent à raccorder ; ce composant seul ne clôt pas le contrat20.

### English integration status

Hub routes require HTTPS. Token issuance, audit and acceptance share one transaction. Confirmation checks database success and supports retry after completion. PostgreSQL serializes admission quotas. Request proof timestamps cannot overflow. Accepted responses require the original CA and an available signing key. Expired tokens are not served; a one-second cleanup task erases plaintext, subject to database availability. Tests use disposable local PostgreSQL, HTTPS and synthetic identities, not hardware. Station client and operator UI integration remain pending.

## Intégration Station et interfaces (0112)

La page Station `/pairing` demande adresse, chaîne, code d’action et accord explicite pour remplacer une liaison. Le Hub affiche Bases → Appairages et un bandeau ; l’opérateur saisit le code de la Station avant acceptation. Les routes de la Station vers le Hub exigent HTTPS ; les routes opérateur conservent la politique d’authentification de l’administration existante.

Le client vérifie le certificat présenté contre l’AC reçue (nom et validité inclus) avant révélation, puis épingle cette AC. Redirections, identifiants dans l’URL et réponses démesurées sont refusés. Les preuves sont partagées dans `rtkc-pairing`. Les mises à jour récepteur restent désactivées. La configuration est revalidée sous verrou et une modification concurrente est refusée ; de nouveaux fichiers privés sont utilisés avant le remplacement atomique de la configuration.

Une confirmation temporairement indisponible est retentée sans réécriture. Le propriétaire peut demander explicitement un redémarrage avec la liaison déjà enregistrée ; l’état reste « confirmation inconnue », jamais « confirmé ». Une perte du processus avant enregistrement oblige à recommencer l’appairage ; après enregistrement la liaison persiste mais la clé éphémère est perdue. Le Hub efface son jeton en clair à expiration.

Essai reproductible : construire `backoffice` et `rtkc-station`, définir `PAIRING_PG_BIN` (binaires PostgreSQL), `PAIRING_PG_LIB` si nécessaire, `PAIRING_HUB_BINARY` (binaire Hub, Station dans le même dossier), `PAIRING_REPORT_FILE`, puis lancer `python3 tests/local/probe-station-hub-pairing-0112.py`. Le banc crée ses dossiers et processus temporaires, utilise exclusivement la boucle locale et les arrête. Il ne commande aucun récepteur.

### English

Station `/pairing` requires an action code and explicit replacement consent. Hub operators compare and enter the displayed code before acceptance. The client verifies the bootstrap certificate against the returned CA, then pins that CA; redirects and credential-bearing URLs are rejected. Configuration validation and fresh private secret files preserve the previous binding on pre-commit failure. Confirmation failure is retried; an explicit restart can retain the saved binding without claiming confirmation. Ephemeral sessions do not survive a process crash. The local test above covers 45 checks using real Station/Hub binaries and disposable PostgreSQL, including concurrency, write failures and stale configuration. Hardware and remote deployment are not covered.
