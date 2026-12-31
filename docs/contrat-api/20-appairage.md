# 20 — Relier une Station au Hub

## Liaison avec attente prolongée

Les sections 20.1 à 20.7 décrivent le service disponible. Les notes d’intégration datées en fin de document sont historiques.

### Premier contact

1. Garder l’hôte saisi. Employer le port externe indiqué par l’exploitant dans `hôte:port`, sinon 8443. `pairing_port` indique le port interne et ne remplace jamais ce choix, même si `HUB_TLS_PORT` diffère. Ignorer l’hôte de `pairing_url` et ne suivre aucune redirection vers une autre adresse.
2. Pour un nom DNS, consulter `https://<nom>/.well-known/rtkc-hub` sur 443 avec la validation du système. Retenir `ca_fingerprint_sha256` d’une annonce vérifiée pour `service=rtkc-hub`. Une IP, une annonce indisponible ou un ancien Hub sans ce champ donnent un premier contact « Identité du hub non vérifiée ». Une empreinte annoncée mais mal formée ou différente impose l’arrêt.
3. Seulement si aucune autorité n’est mémorisée, ouvrir une connexion TLS provisoire au service Stations pour le seul POST initial (§ 20.3). Conserver le certificat serveur de cette connexion. L’autorité ne figure pas nécessairement dans la chaîne TLS. Ne transmettre ni jeton ni secret de publication.
4. Lire `ca_pem` du 201. Valider le certificat serveur avec cette autorité, ses dates de validité et le nom DNS ou l’IP saisis. Calculer le SHA-256 du certificat d’autorité décodé en DER, en hexadécimal minuscule. Pour les comparaisons, décoder les 32 octets des empreintes reçues en acceptant aussi la notation hexadécimale en majuscules séparée par des deux-points. Le résultat doit correspondre au champ du 201 et, si elle existe, à l’empreinte de l’annonce vérifiée. Seule cette dernière concordance justifie « Identité du hub vérifiée ». Arrêter avant la révélation en cas d’échec.
5. Mémoriser l’autorité et vérifier toutes les connexions suivantes avec elle, y compris les ouvertures après redémarrage. Révéler seulement après ces vérifications. Si l’autorité change, arrêter. Après confirmation indépendante de la nouvelle identité auprès de l’exploitant, l’utilisateur doit explicitement réinitialiser la confiance et relancer la liaison. Aucune reprise automatique en premier contact.

La Station garde sa clé privée Ed25519 dans un fichier de mode 0600. Elle doit disposer d’une heure UTC fiable avant de valider TLS et de signer. Si l’horloge est incorrecte, attendre sa synchronisation et l’indiquer à l’utilisateur.

### Échanges avec la Station

1. Ouvrir `POST /api/v1/pairing` selon le § 20.3 en ajoutant `"wait":true` et `"pipelines":["R1"]`, même pour un seul récepteur. Les identifiants de récepteurs sont stables, distincts et ordonnés comme les noms proposés. Un redémarrage conserve la clé et l’adresse puis ouvre une nouvelle demande. L’ouverture seule ne remplace jamais une demande.
2. Lire `expires_at` et `reveal_before` dans le 201. Révéler le nonce dans les deux minutes par le POST signé. Une révélation validée remplace la précédente demande en attente de cette clé. La réponse contient toujours le code pour les anciens clients. Une demande peut être acceptée dès cette étape.
3. Interroger le GET signé du § 20.3 toutes les trois secondes sur la page, toutes les cinq minutes en arrière-plan. Avec `wait`, chaque interrogation signée d’une demande encore en attente repousse son expiration à sept jours. Sans le champ, la durée de dix minutes reste inchangée. Après acceptation, la remise est possible pendant une heure. Une Station absente plus longtemps redemande avec sa clé. Ne jamais prolonger une demande expirée ou refusée.
4. En cas de 429 attendre `Retry-After` secondes avant de recommencer. Une demande refusée interrompt la reprise automatique. Si un accès auparavant confirmé expire, espacer les demandes automatiques d’au moins une heure, avec l’autorité déjà mémorisée.
5. Pour `accepted`, lire les noms réellement attribués et les données de publication dans `hub.bases`. Vérifier que les récepteurs et réglages n’ont pas changé. Enregistrer durablement les réglages, puis envoyer le POST signé de confirmation. La liaison confirmée conserve le couple clé publique et récepteur. Une nouvelle confirmation de ce couple remplace le jeton précédent. Une copie de la clé représente la même Station.
6. L’envoi des corrections à la base liée commence même si aucune position n’avait été déclarée. Le Hub utilise la position RTCM du flux pour décider du passage en service.

### Décision dans le Hub

La liste affiche la demande et les récepteurs proposés. Pour une nouvelle base, envoyer au POST d’acceptation du § 20.5 un nom ou une liste de noms, avec `"create":true`. Le code est facultatif. Si le nom appartient à une autre Station, le Hub propose le premier suffixe libre en commençant par `-2`, sans distinction de casse et archives comprises. Si la clé correspond à une base archivée ou en quarantaine et que le nom donné à l’accord est le sien, ou manque, l’accord est bloqué jusqu’à sa réactivation dans sa fiche. Le nom d’origine compte comme le même nom quand le Hub avait ajouté un suffixe. Avec un autre nom, l’accord crée une nouvelle base. Les noms des services, en particulier NEAR et NEAR4, sont réservés. Pour rattacher une nouvelle clé à une base existante, choisir explicitement la base et transmettre `"replace_existing":true`, ou le code correct d’une ancienne Station. Le remplacement renouvelle la publication et révoque les anciens accès. Aucune base suspendue ou archivée ni clé refusée n’est réactivée automatiquement.

Les demandes non révélées sont limitées à cent, dont trois par adresse. La file révélée contient aussi au plus cent demandes, dont trois par adresse. Un même réseau d’adresses (IPv4 /24, IPv6 /48) prend au plus la moitié des places ; une adresse IPv6 est comptée par /64. Une Station déjà reliée, dont l’accès n’a pas été retiré, n’est comptée ni par adresse ni par réseau et dispose d’un dixième de places en plus, dans la limite de trois demandes non révélées pour sa clé (`max_pending_per_ip`). Au-delà, ses demandes suivent les mêmes règles que celles d’une Station inconnue. L’enrôlement par invitation ne passe pas par cette file. La validation automatique est désactivée à l’installation. Une fois choisie, ses plafonds sont dix par jour et trois par adresse, et la moitié du jour au plus pour un même réseau. Les demandes différées sont réexaminées au plus une fois toutes les dix minutes. Les inscriptions et les créations automatiques partagent dix places d’observation (`max_observed`). Une base déliée rend la sienne. Un accord humain ne consomme aucune de ces places et reste possible quand elles sont toutes occupées. Les exclusions et la zone configurées continuent à s’appliquer.

Pour une base créée par un clic sur « Accepter », la première position cohérente permet la mise en service sans seconde action. Elle reste alors hors de NEAR jusqu’au contrôle de sa position, par le hub ou par un opérateur (`docs/hub-c/near-bases.md`, § 1) : `GET /api/v1/pairing` la nomme dans `near_pending`. Une base acceptée automatiquement ou inscrite par `/api/v1/register` exige « Mettre en service ». Dans les deux cas, prendre la plus récente des observations RTCM 1005 ou 1006 reçues pendant l’attente, de moins de deux minutes. Refuser les coordonnées non valides et les écarts supérieurs à 5 km avec la déclaration. La référence est alors cette dernière position et les coordonnées manquantes sont complétées. À la mise en service sans seconde action, la position publiée devient elle aussi celle qui est reçue : celle de la demande est arrondie au centième. Les autres règles de validation restent applicables.

Pendant l’attente, la base est contrôlée, sans diffusion aux rovers, sans présence dans NEAR, le conseil ou les pages publiques. La liste NTRIP du caster peut afficher son nom de montage avec la mention « Observation » et des coordonnées neutres. « Refuser » archive la base et révoque ses accès. Après mise en service, « Suspendre » utilise la quarantaine. La mise en service retire la marque d’observation. Un retour ultérieur en validation ne la rétablit pas. Les bases déjà en validation avant cette évolution gardent leur fonctionnement.

La révocation par un opérateur ou l’annulation de la validation automatique retire aussi la reprise par clé pour cette base. L’expiration naturelle du jeton conserve la reprise. Un nouvel accord humain avec `create: true` peut attribuer un autre nom libre à une clé écartée, sans remettre en service l’ancienne base. La validation automatique ne le fait jamais.

### Compatibilité

Le code reste disponible pour le parcours rc.2 et les anciens Hubs. Un client récent doit tenir compte de la date d’échéance renvoyée par un Hub ancien. Les installations déjà liées conservent leur jeton. L’enregistrement d’une clé pour les installations antérieures, avant expiration de leur jeton, relève d’une opération distincte.

## 20.1 Principes

L’ouverture engage la Station sur son aléa. La révélation signée établit la demande. La remise attend l’accord, la reprise d’une liaison connue ou la validation automatique choisie par l’exploitant. Les anciens clients calculent encore le code ci-dessous. Le Hub ne publie ce code ni dans la liste des demandes ni dans ses alertes.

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

Appliquer dans l’ordre les contrôles du premier contact ci-dessus.

**1. Demande** — `POST /api/v1/pairing` (public) :

```json
{ "station_pub": "ed25519:…", "commit": "<hex SHA-256 de station_nonce décodé>",
  "name": "basegnss", "edition": "master", "version": "0.1.0",
  "wait": true, "pipelines": ["R1", "R2"], "mountpoints": ["EXA", "EXA2"],
  "lat": 44.6123, "lon": 4.4712, "receivers": ["UM980", "mosaic-X5"] }
```

`lat`, `lon` (11/11, facultatifs) : position approchée de la Station (degrés WGS84), arrondie par le
hub au centième (≈ 1 km) ; montrée à l'administrateur et utilisée par la zone autorisée de la
validation automatique (§ 20.5 bis). `receivers` (facultatif, 16 au plus) : modèles des récepteurs
branchés. Le premier élément de `mountpoints` est le **nom de base proposé**.

`mountpoints` propose un nom par récepteur, dans l’ordre de `pipelines`, ou aucun. Un nom comporte de 1 à
100 caractères parmi les lettres sans accent, les chiffres et `_-.`. Ce n’est qu’une suggestion. Avec
`wait: true`, un nom qui ne respecte pas cette règle est ignoré : la demande reste valable, le rang des
autres noms est conservé et l’opérateur choisit le nom manquant. Sans `wait`, le nom est retiré et la
demande échoue en `400 invalid_pipelines` s’il reste moins de noms que de récepteurs.

→ `201` `{ "id": "pr1.<12>", "hub_nonce": "<base64>", "ca_pem": "…",
"ca_fingerprint_sha256": "…", "expires_at": "…", "reveal_before": "…", "poll_s": 3 }` ;
`429 too_many_requests` au-delà des bornes ; `503 tls_disabled` sans HTTPS des stations.

**2. Révélation** — `POST /api/v1/pairing/{id}/reveal` (signée, § 20.4) :
`{ "station_nonce": "<base64>" }` → `200` `{ "code": "K7Q2-9XMP", "state": "pending", "message": "…" }`
— ou, si la validation automatique l'a acceptée sur-le-champ (§ 20.5 bis), `{ "code": …,
"state": "accepted", "decided_by": "auto", "message": "validée automatiquement" }`. Le
hub vérifie l’engagement. En attente, il prévient l’administration avec une adresse abrégée. Recalculer le code selon le § 20.2 et interrompre la demande s’il diffère. Lire ensuite le GET, même après une révélation déjà acceptée. `poll_s` est l’intervalle de suivi en secondes sur la page (3 par défaut). Le suivi en arrière-plan avec `wait` utilise cinq minutes.

**3. Suivi** — `GET /api/v1/pairing/{id}` (signée), toutes les 3 s :

| `state` | Sens | Page de la Station |
| --- | --- | --- |
| `pending` | en attente de l'administrateur | « Demande envoyée, en attente » |
| `accepted` | acceptée : `hub` présent | enregistre, confirme, redémarre |
| `refused` | refusée | « Refusée par l'administrateur du hub » + Relancer |
| `expired` | échéance dépassée | « Sans réponse : demande expirée » + Relancer |
| `cancelled` | annulée par la Station (point 5) | « Demande annulée » |
| `done` | confirmée | « Reliée au hub » |

Champs ajoutés le 11/11 (toujours présents, `null` tant que rien n'est décidé) :

| Champ | Valeurs |
| --- | --- |
| `decided_by` | `null` (y compris une reprise acceptée), `"admin"` (un administrateur a décidé, ou a annulé une validation automatique) ou `"auto"` (validation automatique) |
| `reason` | motif d'un refus, saisi par l'administrateur (texte d'une ligne, 300 caractères au plus) ou `null` |
| `decided_at` | date de la décision (`…Z`) ou `null` |
| `message` | phrase prête à afficher : « en attente de validation par l'administrateur », « validée par l'administrateur », « validée automatiquement », « refusée : <motif> » (« refusée : sans motif donné » sans motif), « expirée : relancer la demande » |

Une validation automatique annulée par l'administrateur après coup rend `state: "refused"`,
`decided_by: "auto"`, `reason` (« validation automatique annulée par l'administrateur » par
défaut) ; si la Station était déjà en `done`, son jeton est révoqué (401 sur l'API des stations).

`hub` est présent seulement sur le GET en état `accepted`. L’objet contient `mountpoint`, `token`, `scopes`, `ca_pem`, `update_signing_key`, `caster_port` et `bases` (§ 20.5 ter). La Station construit elle-même son URL avec l’hôte et le port retenus au départ. Elle utilise `state` pour décider, même si `decided_by` est nul. Les libellés de la révélation ne déterminent pas le type de reprise.

Après redémarrage avant l’écriture durable, refaire une demande avec la même clé et les mêmes identifiants de récepteurs. Après écriture, si la confirmation reste à envoyer et que l’identifiant est conservé, rejouer `confirm` avec cet identifiant. Le résultat `done` est idempotent. Si l’identifiant a été perdu avant confirmation, redemander avec la même clé. Une Station déjà confirmée reprend ses accès existants, sans nouvelle demande au démarrage.

**4. Confirmation** — `POST /api/v1/pairing/{id}/confirm` (signée, corps `{}`) après écriture de la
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

Signer les octets UTF-8 sans saut de ligne final, avec un espace entre les cinq termes. Méthode en majuscules, temps décimal identique à l’en-tête, empreinte hexadécimale minuscule calculée sur les octets exacts envoyés. Le chemin commence par `/api/v1/pairing/`, suivi de l’identifiant exact puis de `/reveal`, `/confirm` ou `/withdraw` pour les POST. Aucun suffixe sur le GET, aucun hôte, paramètre ni barre finale. Pour le GET sans corps, l’empreinte des zéro octet est `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`. Le corps `{}` des POST a sa propre empreinte.

### Réactions du client

**Où lire le code d’erreur.** Prendre le champ `code` s’il existe, sinon le champ `error`. Les routes d’appairage rendent `{"error":"bad_state","message":"phrase à afficher"}`, sans champ `code`. Les refus communs à tout le Hub (`host_refused`, base de données indisponible) rendent `{"error":"phrase à afficher","code":"host_refused","retryable":false,…}`. Si le corps n’est pas du JSON ou si le code est inconnu, décider d’après le statut HTTP. Ne jamais décider d’après une phrase.

| Réponse | Action |
|---|---|
| 409 `too_late` | La révélation arrive après `reveal_before`, avec ou sans `wait`. Ouvrir une nouvelle demande avec la même clé et un nouvel aléa, sans attendre l’utilisateur. |
| 409 `bad_state` | Relire l’état par GET signé. Ne pas répéter une révélation déjà reçue. Respecter les états terminaux. |
| 409 `ca_changed` | Arrêter et faire vérifier l’autorité. |
| 409 `unavailable` | Arrêter la remise et demander à l’exploitant de vérifier l’état de la liaison. |
| 409 `already_accepted` | L’annulation arrive après l’accord. Relire l’état par GET signé. |
| 400 `invalid_key`, `invalid_commit`, `invalid_pipelines`, `invalid_body`, `invalid_nonce`, `commit_mismatch`, `invalid_proof` | Demande mal formée. Ne pas la répéter telle quelle. Signaler le défaut du logiciel. |
| 400, 415 ou 422 avec un corps en texte brut | JSON illisible, type de contenu incorrect, champ absent ou de mauvais type. Même conduite. |
| 401 `bad_signature` | Vérifier l’horloge (écart maximal 120 secondes), la clé, le chemin et les octets signés avant tout nouvel essai. |
| 403 `host_refused` | Vérifier le nom avec l’exploitant et faire corriger la configuration du Hub. |
| 403 `tls_required` | Employer HTTPS et le port des Stations. |
| 404 `not_found` | Demande inconnue du Hub. Vérifier l’identifiant, puis ouvrir une nouvelle demande avec la même clé. |
| 429 `too_many_requests` | Attendre le délai `Retry-After`. Si la révélation n’est alors plus possible, recommencer l’ouverture. |
| 500 `internal` et autres 5xx | Panne passagère du Hub. Réessayer plus tard en espaçant les essais. Une confirmation se rejoue avec le même identifiant. |
| 503 `key_unavailable` | Différer le GET et réessayer pendant la période de remise. |
| 503 `tls_disabled` | Faire activer le service HTTPS des Stations sur le Hub. |

## 20.5 Côté hub (administrateurs)

### Délier une Station

**Délier** s’applique à tous les récepteurs de la Station. Les bases gardent leur nom, leur propriétaire, leur état et leur historique. **Archiver** reste une action distincte sur une seule base.

- `GET /api/v1/pairing/linked` renvoie `{"stations":[{"station_id":"…","name":"…","mountpoints":["EXA","EXB"],"kind":"paired"}]}`. Une entrée `paired` regroupe les liaisons confirmées pour la même clé. Le filtre `?mountpoint=EXB` conserve tous les noms de la Station concernée.
- Une base locale sans clé confirmée est traitée séparément. `kind: "legacy"` signale un jeton, une invitation ou un accès ancien, même si les demandes d’appairage ont été purgées. `kind: "password"` signale le seul mot de passe de publication d’une base en validation, en service ou dégradée. Dans ce cas, le bouton **Couper la publication** appelle la même route et ne concerne que cette base.
- Après une seule confirmation, `POST /api/v1/bases/EXB/unlink-station` reçoit `{"station_id":"…"}`. Un identifiant périmé donne 409. Ces deux routes sont réservées aux comptes humains opérateurs et administrateurs. Le retrait suit les règles de double authentification du Hub.
- Le Hub retire tous les jetons, les invitations et les mots de passe de publication des bases concernées. Il annule les remises en cours, recharge les droits et demande la coupure des sources déjà connectées. Il répond `200 {"ok":true}` en cas de succès. Une réponse `502` avec `code: publication_pending` indique que les accès ont été retirés mais que la coupure de la publication reste à vérifier. Les relevés suivants réessaient la coupure.
- Une nouvelle demande avec la même clé exige l’accord d’un opérateur, même si les nouvelles Stations sont acceptées automatiquement. Le Hub reconnaît le récepteur ou, si son identifiant a changé, le nom de base proposé par cette même clé. Pour chaque base encore disponible, `existing_bases` indique `linked: true`, `unlinked: true` et le nom conservé. L’accord avec `create: true` et ce nom, ou sans nom proposé, rétablit la publication avec de nouveaux identifiants. L’opérateur peut donner un autre nom : l’accord crée alors une nouvelle base et l’ancienne reste déliée. Aucun ancien accès n’est réactivé. Régénérer le mot de passe de publication d’une base déliée la confie à un autre équipement : son ancienne Station ne la retrouve plus, et sa nouvelle demande attend toujours l’accord d’un opérateur. Sans trace de la clé (clé neuve, ou liaison ancienne attestée par plusieurs Stations), le Hub ne peut pas attribuer une ancienne base sur la seule foi de son nom. Il traite alors la Station comme nouvelle : si la validation automatique est allumée, elle peut recevoir sans accord une autre base, en observation jusqu’à sa mise en service, jamais l’ancienne.

### Demandes et décisions

- `GET /api/v1/pairing` (opérateur) donne les demandes, leur échéance, les récepteurs et les noms proposés. Pour une demande en attente, `existing_bases` donne l’état de chaque nom de `proposed`, dans le même ordre : `null` si le nom est libre, sinon `{"mountpoint","state","available","linked"}`. `available` indique que la base peut être remplacée. `linked` indique la base déjà liée à la clé de ce récepteur, que le Hub retrouve sans remplacement.
- En cas d’homonymie, `suggested_mountpoints` indique les noms que l’accord donnerait dans l’ordre des récepteurs. Vigie les affiche et envoie `"exact_mountpoints":true` à l’acceptation. Si le calcul donne entre-temps d’autres noms, le Hub répond 409 `mountpoints_changed`. Relire la demande et faire confirmer les nouveaux noms. Les clients qui omettent ce champ conservent l’attribution de noms libres.
- `POST /api/v1/pairing/{id}/accept` (opérateur, double authentification selon le réglage) reçoit par exemple `{"mountpoint":"EXA","create":true}`. Le code est facultatif pour une nouvelle base. Pour un remplacement, envoyer `replace_existing: true` ou le code d’un ancien client. Un code fourni et incorrect donne 409. Les portées par défaut de `scopes` sont `status:read`, `telemetry:write`, `reference:declare`, `metadata:write`, `operations:read`.

- `POST /api/v1/pairing/{id}/refuse` (opérateur) : refus, alerte levée. Corps facultatif
  `{ "reason": "…" }` (11/11) : le motif que la Station affiche.
- `accept` accepte aussi `"create": true` (11/11) : si la base n'existe pas, elle est créée
  (locale, « en validation », position approchée de la Station) dans la même transaction que le
  jeton ; sans ce drapeau, une base inconnue reste un `404`.

## 20.5 bis Validation automatique (11/11)

Désactivée par défaut. `GET /api/v1/pairing/auto` (opérateur) rend `{ "policy": {…},
"auto_today": n, "can_edit": bool }` ; `PUT /api/v1/pairing/auto` (administrateur, journalisé)
enregistre `{ "enabled": bool, "max_per_day": 1–500, "max_per_ip_per_day": 1–10,
"max_pending": 10–1000, "max_pending_per_ip": 1–50, "max_observed": 1–500,
"zone": null | { "lat", "lon", "radius_km": 1–5000 }, "exclusions": ["203.0.113.", "essai", "EXA"] }`.
`max_pending` et `max_pending_per_ip` valent pour les demandes non révélées et pour la file révélée,
séparément. Absents du PUT, les trois derniers nombres gardent leur valeur. La version précédente du hub
ignore ces trois réglages et ramène les deux premiers à 10 et 3.
À la révélation, une demande est acceptée sans humain si tous les critères tiennent : nom de base
proposé valable et **libre** (une base existante ne se relie jamais automatiquement), aucune
exclusion (début d'adresse IP, morceau du nom de la Station, nom de base ; sans casse), aucun accès
retiré à cette clé (Station déliée ou remplacée, jeton révoqué ; un seul retrait suffit, même ancien
et suivi d'accords pour d'autres bases, sauf si la même base lui a été rendue : chaque récepteur
ajouté attend alors un opérateur), position
dans la zone si une zone est réglée, et plafonds sur 24 h (en tout, par adresse et par réseau ; une validation
annulée compte toujours). La base est créée « en validation », le jeton émis comme par un
opérateur ; le journal de modération reçoit `pairing_auto_accepted`, et une alerte
`pairing-auto:<id>` (avertissement) « validée automatiquement : … » prévient l'administrateur.
Sinon la demande attend, et `GET /pairing` donne les critères manqués (`auto_checks.reasons`).
`POST /api/v1/pairing/{id}/cancel` (opérateur, `{ "reason": "…" }` facultatif) annule une
validation automatique : jeton révoqué, base créée pour l'occasion archivée si elle est encore en
validation, journal `pairing_auto_cancelled`.
- Vigie présente les demandes dans Bases › Appairages. Quand toutes les bases proposées par plusieurs récepteurs existent et sont disponibles, une seule case les remplace. Si une partie seulement existe, Vigie l’explique et n’envoie pas l’accord tant qu’un nom désigne une base existante. Le code est proposé uniquement pour remplacer une ancienne Station.

## 20.5 ter Annonce, plusieurs récepteurs, identifiants de source

- **Annonce.** `GET /.well-known/rtkc-hub` est public. Il rend `service`, `name`, `version`, `pairing_url` et `pairing_port` (tous deux potentiellement nuls), et `ca_fingerprint_sha256` si disponible. `pairing_url` et l’adresse affichée par Vigie portent le port publié (`HUB_TLS_PORT`), `pairing_port` le port interne. Appliquer les règles du premier contact.
- **Plusieurs récepteurs.** La demande porte `pipelines: ["id1", "id2", …]` (16 au plus), alignés
  sur `mountpoints` (nom proposé pour chacun : le point de montage de son caster actuel). Un seul
  code. `accept` prend `mountpoints: [...]` (un nom par récepteur, pré-remplis, modifiables ;
  `mountpoint` seul reste admis). Les identifiants `pipelines` sont distincts et comportent de 1 à 64 caractères ASCII parmi les lettres, chiffres et `_-.`. Si aucun nom n’est proposé, omettre `mountpoints` avec `wait: true`. Une création automatique utilise uniquement un nom libre.
  L'annulation d'une validation automatique révoque tous les jetons et archive les bases créées encore en validation.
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
- La Station n'envoie que les récepteurs cochés et branchés (16 au plus), et rien d'autre dans
  `receivers` ; le hub donne l'état de la base (`base_state` : `validation`, `active`…) dans
  `GET /api/v1/station/generations`, que la Station affiche tel quel.
- Compatibilité : champs ajoutés seulement ; un hub d'avant ignore `pipelines` et ne relie que
  le premier récepteur, une Station d'avant ignore `bases` et `caster_port`.

## 20.6 Côté Station (mission un agent)

La Station propose une adresse et le bouton « Relier ». Elle demande confirmation avant de remplacer une liaison existante et conserve les fichiers privés en mode 0600. Elle ne confirme qu’après contrôle et écriture des réglages. Le parcours des anciens Hubs peut encore demander d’afficher un code.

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
