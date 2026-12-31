# 17 — Mises à jour des stations (versions de Station de RTK Community en OTA)

**Objet.** Le dépôt de la Station est public. Pour les mises à jour planifiées,
le Hub distribue les binaires aux Stations. Ce document fixe le contrat entre le hub (qui publie et
planifie) et la station (qui décide, télécharge, vérifie, bascule et rend compte), dans le cadre
des documents 11 (événements), 14 (notification = réveil, jamais une commande) et 15 (rapports).

## 17.1 Principes

- **Le hub ne commande pas la station.** Il publie une version et un *plan* ; la station lit le
  plan par l'API des stations, vérifie ses préconditions locales et agit dans la fenêtre. Un plan
  annulé ou suspendu n'est plus servi : une station qui relit ne fait rien.
- **Jamais automatique sans plan.** Une version publiée n'est installée nulle part tant qu'un
  opérateur n'a pas créé un plan qui la vise.
- **Signé, vérifié, réversible.** Chaque version est signée par le hub (Ed25519) ; la station
  vérifie la taille, le SHA-256 et la signature avec la clé qu'elle a épinglée au raccordement ;
  elle garde la version précédente et y revient d'elle-même si la nouvelle ne tient pas.
- **Par lot et par heure.** Un plan découpe les stations visées en lots ordonnés, chacun avec une
  heure de début (et un décalage aléatoire propre à chaque station), une fenêtre et une pause ; il
  s'arrête seul au-delà d'un seuil d'échecs.

## 17.2 Versions publiées (hub)

L'administrateur dépose l'exécutable ELF dans le corps de
`POST /api/v1/updates/releases/upload`. Il indique `X-Version`, `X-Edition` (`station`),
`X-Arch` et, s'il le souhaite, `X-Notes`. L'en-tête `X-Project-Manifest` contient
le fichier officiel `*.manifest.json` encodé en base64 standard avec bourrage
(6 144 octets au maximum avant encodage). Ce document contient `manifest` et `signature`.

Le hub vérifie la signature Ed25519 du projet avec la clé de publication de la Station.
Il compare l'édition, l'architecture, la version, la taille et l'empreinte SHA-256
du binaire. Sans preuve officielle concordante, le dépôt est refusé. Les anciens
dépôts restent consultables. Seules les versions vérifiées sont proposées aux bases.
L'installation manuelle sur place garde ses propres règles.

Le hub ajoute le document complet sous `project` dans son propre manifeste et signe
l'ensemble avec sa clé. Chacune des deux signatures porte sur le JSON compact de son
manifeste avec les clés triées. Exemple abrégé du manifeste du hub :

```json
{"edition":"station","arch":"aarch64-musl","version":"0.6.0","size":9123456,
 "sha256":"…","published_at_utc":"2026-11-04T12:00:00Z","hub_instance_id":"8f0c…",
 "project":{"manifest":{"version":"0.6.0","…":"…"},"signature":"ed25519:…"}}
```

`GET /api/v1/updates/releases` (opérateur) renvoie la liste. Le champ facultatif
`official` de chaque version indique si la preuve du projet correspond au fichier.
Le booléen `receiver_firmware` indique si le hub autorise les micrologiciels (document 18).

Avec `?preview=true`, le champ facultatif `preview` donne le `release_id` de la première
version officielle de la liste et les `stations` envisagées. Il vaut `null` si aucune
version ne convient. Chaque ligne donne le point de montage (`mountpoint`), le réseau
(`network`), la version et l'architecture connues (`version`, `arch`), la voie observée
(`path` vaut `tunnel`, `https`, `outside` ou `unknown`) et la décision (`eligible`, `reason`).
Seul le motif `ready` autorise la sélection. Les motifs `pending`, `vpn_required`,
`edition`, `architecture` et `current` signalent respectivement un contact à attendre,
un tunnel nécessaire, une édition ou une architecture différente et une version déjà
installée ou plus récente. Le dernier contact authentifié avec le service de mise à jour
reste en mémoire moins de vingt minutes. Il peut disparaître plus tôt en cas de
redémarrage ou de remplacement dans le cache. Le hub vérifie de nouveau le choix à la
création du plan et contrôle le transport à chaque requête.

`DELETE …/releases/{id}` (admin) refuse une version visée par un plan actif.
La Station utilise la clé du hub épinglée dans `station.toml`. Le champ
`update_signing_key` de `GET /api/v1/meta` donne sa valeur publique.
La rotation suit les déclarations de `update_key_rotations` (§ 17.7 bis).

Mise à jour manuelle (page de la Station, hors plan) : `GET …/releases/{id}/binary` et
`GET …/releases/{id}/signed.json` (opérateur, en pièce jointe) donnent le binaire et
`{"manifest": …, "signature": "ed25519:…"}`, le fichier que la Station exige avec l'envoi
(en-tête `x-update-manifest`). Pour cet envoi, la clé doit être épinglée à la main
(`[station] update_signing_key`) : une clé jointe à l'envoi n'est jamais acceptée.

## 17.3 Plans de déploiement (hub)

`POST /api/v1/updates/rollouts` (opérateur) :

```json
{"release_id": 12, "name": "0.6.0 réseau Auvergne",
 "select": {"mountpoints": ["CT01","CT02"], "network": "AUV", "edition": "station", "all": false},
 "batches": [
   {"at_utc": "2026-11-05T02:00:00Z", "share": 0.05, "min": 1},
   {"at_utc": "2026-11-06T02:00:00Z", "share": 0.25},
   {"at_utc": "2026-11-07T02:00:00Z", "share": 1.0}],
 "window_min": 120, "jitter_min": 15, "max_failures": 2, "pause_on_failure": true}
```

- `select` réunit les critères. Le hub retient les bases locales **actives ou dégradées**
  joignables selon le § 17.2. Il compare les caractéristiques connues de la Station
  (annonce HTTPS ou document 12, `software`) avec la version choisie. La Station contrôle
  toujours elle-même la compatibilité avant le téléchargement.
- `batches` : parts cumulées (`share`) de l'effectif trié par point de montage (stable) ou listes
  explicites (`mountpoints`) ; `min` : effectif minimal du lot (canari). Chaque station reçoit
  `not_before = at_utc + aléa(0, jitter_min)` et `not_after = not_before + window_min`.
- `max_failures` : au-delà, le plan passe en `paused` et les lots suivants ne sont plus servis ;
  l'opérateur reprend (`POST …/rollouts/{id}/resume`), annule (`…/cancel`) ou relance les échecs.
- États du plan : `planned`, `running`, `paused`, `done`, `cancelled`. États par station
  (`station_updates`) : `planned`, `served` (lu par la station), `downloading`, `applied`
  (basculée, en attente de confirmation), `confirmed`, `failed` (avec `error`), `rolled_back`,
  `skipped` (préconditions), `cancelled`.

`GET /api/v1/updates/rollouts`, `GET …/rollouts/{id}` (stations et états), `POST …/{id}/cancel`,
`POST …/{id}/resume`, `GET /api/v1/updates/fleet` (effectif par édition, architecture et version,
d'après les métadonnées déclarées et les confirmations).

## 17.4 Ce que lit la station

`GET /api/v1/station/update` (jeton de station, portée `status:read`) :

- `204` : rien de planifié pour cette station.
- `200` :

```json
{"update_id": 345, "rollout_id": 7,
 "release": {"version":"0.6.0","edition":"station","arch":"aarch64-musl","size":9123456,
             "sha256":"…","notes":"…","url":"/api/v1/station/update/345/binary",
             "manifest": {…}, "signature": "ed25519:<base64>"},
 "not_before_utc": "2026-11-05T02:07:00Z", "not_after_utc": "2026-11-05T04:07:00Z",
 "confirm_within_s": 300, "time_scale": "UTC"}
```

La lecture marque l'entrée `served`. L'événement `update_planned` (document 11, `data` :
`update_id`, `version`, `not_before_utc`) et la notification `cache_invalidate` (document 14)
réveillent une station qui ne relit pas souvent ; la lecture longue des événements reste la voie
normale. `GET /api/v1/station/update/{id}/binary` : le binaire (jeton de station, `ETag`,
`Content-Length`, reprise par `Range`).

## 17.5 Ce que fait la station

1. Hors fenêtre : rien. Dans la fenêtre, **préconditions** : chaîne en service depuis plus de
   5 min (pas en pleine reprise), pas de mise à jour en cours, espace disque ≥ 3 × la taille,
   version strictement plus récente que la courante, édition et architecture égales aux siennes, horloge
   synchronisée. Sinon `skipped` avec la raison (relu au prochain passage dans la fenêtre).
2. **Téléchargement** dans `bin/<version>/` (reprise par `Range`), **vérification** taille,
   SHA-256, signature du manifeste avec la clé épinglée, et cohérence manifeste ↔ annonce.
   Échec → `failed` (`checksum`, `signature`, `download`), fichier effacé.
3. **Bascule A/B** : `bin/previous` ← `bin/current`, `bin/current` ← nouvelle version, marqueur
   `bin/pending.json` (`version`, `update_id`, `started_at_utc`, `attempts: 0`), rapport
   `applied`, puis arrêt propre (code de sortie 75) ; systemd relance.
4. Le **lanceur** (`station-launcher`, installé par `install.sh`, hors de portée du service) lit
   `pending.json` à chaque démarrage : il incrémente `attempts` ; au-delà de 3 démarrages sans
   confirmation, ou si `started_at_utc` date de plus de 15 min, il remet `current` ← `previous`,
   écrit `rollback.json` et lance l'ancienne version.
5. La nouvelle version, une fois la chaîne relancée **et** le hub joint (status ou télémétrie
   acceptés), dans `confirm_within_s` : efface `pending.json`, rapporte `confirmed` (version,
   durée totale, coupure du flux en secondes). Si elle démarre mais ne peut pas confirmer (hub
   injoignable), elle n'efface pas le marqueur : le lanceur reviendra en arrière au-delà du délai —
   une mise à jour qui coupe la liaison au hub est une mise à jour ratée.
6. Au démarrage après un retour arrière (`rollback.json` présent) : rapport `rolled_back` avec la
   raison, puis le marqueur est archivé dans `bin/history/`.

**Binaire installé prioritaire quand il change.** Le lanceur garde l'empreinte du binaire installé
(`bin/installed.sha256`) ; si l'opérateur le remplace (nouvelle image, `install.sh` relancé) alors
qu'aucune bascule n'est en attente, `bin/current` et `bin/previous` sont oubliés (trace dans
`bin/history/`) : une version poussée par le hub ne masque jamais celle que l'opérateur vient
d'installer.

**Conteneur Docker.** Même mécanisme, sans agent d'hôte : le lanceur est l'`ENTRYPOINT` de l'image
(`deploy/docker/station.Dockerfile`, Station C23 depuis la sortie du Rust), `STATION_BASE_DIR=/var/lib/rtkc-station` est le volume
persistant, et `restart: unless-stopped` (compose comme `start-station.sh`) relance le conteneur sur
le code 75. Les versions sont posées dans le volume, l'image n'est pas modifiée ; une nouvelle image
reprend la main (règle ci-dessus). Les binaires de l'image sont liés à la glibc : publier pour les
conteneurs l'architecture `aarch64-gnu` ou `x86_64-gnu`, et `-musl` pour les installations systemd
(archives de `release-station.yml`). Chaque station annonce la sienne et refuse les autres.

## 17.6 Rapports

Après la fin de la fenêtre, le hub clôt les entrées en attente avec la raison « fenêtre manquée ».
Un téléchargement ou une application déjà commencé bénéficie de 24 h supplémentaires, puis un rapport reçu après clôture obtient 409.

`POST /api/v1/station/update/{id}/report` (jeton de station, `status:read` ou `telemetry:write`, idempotent par
`Idempotency-Key`) : `{"state": "downloading|applied|confirmed|failed|rolled_back|skipped",
"version": "…", "reason": "…", "duration_s": 42, "stream_gap_s": 9, "occurred_at_utc": "…"}`.
Le hub met à jour l'entrée, le plan (compte des échecs, pause), la flotte, et journalise.
Les erreurs techniques détaillées passent par le document 15 (`code` : `update_download`,
`update_signature`, `update_rollback`).

## 17.7 Sécurité

- Binaire servi seulement à la station visée, avec son jeton ; jamais de liste des versions ni de
  binaire sans jeton.
- Clé de signature Ed25519 du hub : privée dans `HUB_UPDATES_DIR/signing.key` (0600, créée au
  premier usage), publique dans `/meta` ; la station ne tient aucune confiance dans TLS seul pour
  le binaire (la signature couvre le manifeste, le SHA-256 couvre le binaire).
- Le service systemd reste durci : seul `/var/lib/rtkc-station` est inscriptible ; le lanceur
  et `install.sh` sont à root, le service n'y touche pas.
- Journal côté hub : qui a publié, qui a planifié, chaque rapport ; côté station : `bin/history/`.
- **Programme de la Station.** La Station vérifie la signature du hub avec sa clé épinglée,
  puis la signature du projet avec sa clé de publication embarquée. Elle exige les cinq mêmes
  valeurs dans les deux manifestes et dans l'annonce. Ces contrôles s'appliquent aussi dans
  le tunnel, avant tout téléchargement. La version doit être strictement plus récente.
  La taille et l'empreinte sont contrôlées à nouveau sur le fichier reçu.
- **Transport.** Sur HTTPS, une Station qui vérifie les deux signatures annonce
  `X-Station-Update: project-v1/1.0.0/x86_64-gnu` (version installée et architecture)
  sur chaque requête du programme (`GET /station/update`, `GET /station/update/{id}/binary`,
  `POST /station/update/{id}/report`). Hors tunnel, le hub exige à la fois une connexion TLS,
  cette capacité et une version stable au moins égale à 1.0.0. La version seule ne suffit pas.
  Les anciennes Stations gardent le tunnel WireGuard. La boucle locale reste disponible
  pour les essais. L'adresse et le transport proviennent de la connexion.
  Sans la voie requise, le hub répond `403 vpn_required`. Le micrologiciel du récepteur
  garde son circuit distinct ([contrat 18](18-firmware-recepteurs.md)).

## 17.7 bis Changement de la clé de publication

L'administrateur confirme le changement par `POST /api/v1/updates/signing-key/rotate`
avec double authentification et le corps `{"reason": "…", "force": true}`.
La confirmation explicite reste obligatoire (409 si elle manque).
La nouvelle clé
est d'abord préparée (`signing.key.new-*`), la déclaration enregistrée, puis seulement la clé
mise en service ; après un arrêt entre les deux, le démarrage suivant la met en service. Le hub crée une nouvelle clé, garde
l'ancienne à part (`signing.key.prev-<horodatage>`, reprise par la sauvegarde chiffrée), re-signe
toutes les versions publiées (`update_releases`) et tous les firmwares (`receiver_firmwares`,
contrat 18) avec la nouvelle, et publie une **déclaration** :

```json
{ "statement": { "kind": "rtkc-update-key-rotation", "hub_instance_id": "8f0c…", "seq": 1,
                 "old_key": "ed25519:…", "new_key": "ed25519:…", "rotated_at_utc": "…" },
  "signature_old": "ed25519:…", "signature_new": "ed25519:…" }
```

signée (octets canoniques du `statement`, comme le manifeste) par l'**ancienne** clé
(continuité) et par la **nouvelle** (possession). Elle est servie :
- dans `GET /api/v1/meta` → `"update_key_rotations": [ … ]`, toutes les déclarations dans
  l'ordre (`seq`) : la chaîne complète ;
- comme événement `update_key_rotation` (`warning`, document 11) à chaque base non archivée,
  `data` = la déclaration.

Depuis la version **1.0.0-rc.1**, une Station qui dispose déjà de la clé du hub
lit la chaîne dans `/meta` et la vérifie de proche en proche. Pour chaque changement,
`old_key` doit correspondre à la clé courante, les deux signatures doivent être valables
et `kind` doit valoir `rtkc-update-key-rotation`. La Station adopte alors `new_key`.
Elle attend la fin des opérations en cours avant d'enregistrer la nouvelle clé
`update_signing_key` du bloc `[[hub]]` et de demander un redémarrage (code 76).
Une clé sans lien vérifiable avec la clé épinglée est refusée. Une ancienne version
qui ne suit pas la chaîne demande une intervention sur place. La clé de l'envoi manuel
dans `[station]` reste distincte.

Limite : la déclaration protège un changement **prévu** (migration, durée de vie). Une clé
**compromise** peut aussi signer une déclaration vers la clé d'un attaquant : dans ce cas, la
nouvelle clé s'épingle à la main sur chaque station (Bases › Récepteurs, ligne à copier) après
avoir révoqué les jetons concernés.

## 17.8 Essais

- Unitaires : signature et vérification du manifeste ; découpage des lots (parts, `min`, aléa) ;
  automate d'état du plan (pause au seuil) ; lanceur (script) : attempts, rollback, historique.
- e2e : publication d'une « version » factice (le binaire courant renommé), plan sur CT01 avec
  fenêtre immédiate, la station simulée lit, télécharge, vérifie, rapporte `applied` puis
  `confirmed` ; un second plan avec un binaire corrompu → `failed checksum`, plan en pause.

### Intégration Station 0115 — état durable / durable state

La Station vérifie la chaîne reçue par `/meta` et enregistre la nouvelle clé et
`update_key_history` dans **un même remplacement atomique** de `station.toml`.
L’historique retient l’URL canonique, l’ancre initialement épinglée, les déclarations
vérifiées et leur dernière séquence. Le démarrage refuse un historique incohérent
avec la clé. Un préfixe antérieur à l’ancre initiale est explicitement ignoré ; il
ne donne aucune confiance supplémentaire. Après la première rotation, le suffixe
déjà retenu doit rester identique. Chaînes bornées à32 déclarations et64Kio.

Une tâche Station ou firmware déjà déposée retarde la rotation. La garde commune
empêche de déposer une tâche sous l’ancienne clé pendant la transaction. Une fois
la configuration enregistrée, sortie76 : les tâches sont recréées avec la nouvelle
clé au redémarrage. Aucun accusé réseau n’est nécessaire au commit local et une
relecture de la même chaîne après redémarrage ne provoque pas une nouvelle sortie.
Le journal0101 reste un prototype indépendant hors ligne ; il n’est pas une
seconde source de vérité à synchroniser.

Limite explicite : la restauration simultanée de toute la configuration locale
peut aussi restaurer une ancienne confiance. Aucun compteur matériel ni témoin
externe anti-recul n’est prétendu ici. Une clé compromise exige toujours une
réinitialisation manuelle de confiance, pas l’acceptation aveugle d’une rotation.

EN: Station commits the pinned key and its bounded verified history in one atomic
configuration replacement. Startup verifies endpoint, anchor, signatures, sequence
and resulting key. Existing staged work defers rotation. The shared write gate
excludes concurrent staging under old trust; exit76 then rebuilds workers with the
new key. Re-reading an already committed chain is idempotent. The offline0101
journal is not used as a second persistence source. Complete local configuration
rollback is not prevented by a hardware counter or external witness.
