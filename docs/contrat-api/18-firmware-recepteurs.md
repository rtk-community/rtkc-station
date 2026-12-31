# 18 — Firmware des récepteurs sur ordre du hub

**Objet.** Demande du propriétaire (4/11, 11 h 08) : mettre à jour le firmware des récepteurs
« depuis le hub et/ou la station en OTA, sans avoir recours aux logiciels tiers » (RxTools,
UPrecise, u-center). Les procédures elles-mêmes sont dans la Station (`station-core/src/firmware.rs`
pour Septentrio, `firmware_unicore.rs` pour Unicore, utilisables à la main avec
`--upgrade-firmware`) ; ce document fixe le **dépôt** des fichiers sur le hub, l'**ordre** passé à
une base, et ce que la station lit, vérifie, exécute et rapporte. Même cadre que le contrat 17 :
le hub ne commande pas, il publie un ordre que la station lit et qu'elle exécute si elle l'accepte.

## 18.1 Principes

- **Triple accord.** Rien ne se passe sur une base dont le propriétaire n'a pas écrit
  `receiver_updates = true` dans la section `[hub]` de `station.toml`, ni avec un jeton sans la
  portée `receiver:update` (donnée par l'opérateur du hub, jamais par défaut), ni sur un hub où
  l'opérateur n'a pas ouvert la fonction (`HUB_RECEIVER_FIRMWARE=on`, fermée par défaut : dépôt
  et ordres en `403 feature_disabled`, `GET /station/receiver-update` en 204, fichier en `403`).
- **Jamais automatique.** Un fichier déposé n'est installé nulle part sans un ordre d'un
  administrateur, par base, avec une fenêtre (15 min à 7 jours).
- **Signé et vérifié.** Le manifeste de chaque fichier est signé par la clé Ed25519 du hub (celle
  du contrat 17). La station la tient de sa configuration seulement (`update_signing_key` dans la
  section `[hub]` de `station.toml`, copiée depuis Bases › Récepteurs ou `GET /api/v1/meta`) :
  elle ne la lit plus sur le hub, et sans elle n'exécute aucun ordre. La station vérifie la signature, la concordance de
  l'annonce et du manifeste, la taille et le SHA-256, puis — au moment d'agir — que le récepteur
  branché est bien le produit visé (`lif, Identification` ou `VERSIONA`) : sinon rien n'est envoyé.
- **Hors chaîne.** La chaîne tient le port du récepteur : la station télécharge, vérifie, écrit la
  tâche, puis s'arrête (code de sortie **77**) ; relancée par systemd, Docker ou le lanceur, elle
  exécute la tâche **avant** d'ouvrir ses entrées, puis démarre normalement et rapporte.
- **Option de l'administrateur.** `HUB_RECEIVER_FIRMWARE=off` par défaut. La mise à jour du hub
  conserve le réglage existant, les fichiers et l'historique. Option éteinte, aucun ordre ni
  binaire n'est envoyé.
- **Tunnel obligatoire.** Les routes Station exigent une connexion venant du tunnel WireGuard
  du hub ou de la boucle locale du banc (`403 vpn_required` ailleurs). La voie HTTPS du
  programme (contrat 17) ne s'applique jamais au micrologiciel.
- **Un à la fois.** Un seul ordre en cours par base ; une seule tâche à la fois par station (une
  Master à plusieurs récepteurs les fait l'un après l'autre).
- **Constructeurs.** Le hub ne télécharge rien chez un constructeur et ne redistribue rien hors du
  réseau ; l'administrateur dépose lui-même le fichier obtenu du constructeur. **u-blox** : la
  procédure de mise à jour du firmware n'est pas publiée, le dépôt est refusé ; la configuration
  u-blox se fait depuis la Station (`--diff-profile`, `--apply-profile`, `--restore-profile`).

## 18.2 Dépôt (hub)

`POST /api/v1/receivers/firmwares/upload` (administrateur), corps = le fichier, en-têtes :

| En-tête | Valeur |
| --- | --- |
| `X-Brand` | `septentrio` ou `unicore` |
| `X-Product` | Septentrio : obligatoire, tel que `lif, Identification` le nomme (`mosaic-X5`) ; Unicore : lu dans l'en-tête du paquet (nombre magique `A5 A4 A3 A2`, nom à l'octet 0x9C), facultatif et vérifié s'il est donné |
| `X-Version` | version **attendue après installation** (`4.15.0` ; Unicore `R4.10Build20739` ou le numéro de build) |
| `X-File-Name` | nom du fichier (`.suf` pour Septentrio, `.pkg` pour Unicore) |
| `X-Notes` | facultatif (≤ 8 Kio) |

128 Mio au plus. Fichier rangé sous `HUB_UPDATES_DIR/receivers/<sha256>`. Doublon (marque, produit,
version) : `409`. Manifeste signé :

```json
{ "kind": "receiver_firmware", "brand": "septentrio", "product": "mosaic-X5", "version": "4.15.0",
  "file_name": "mosaic-x5-4.15.0.suf", "size": 31457280, "sha256": "…",
  "published_at_utc": "2026-11-04T20:00:00Z", "hub_instance_id": "…" }
```

`GET /api/v1/receivers/firmwares` (opérateur) ; `DELETE /api/v1/receivers/firmwares/{id}`
(administrateur) : `409` si un ordre en cours le vise ; une fiche déjà utilisée par un ordre est
gardée (historique), seul le fichier part.

## 18.3 Ordres (hub)

`POST /api/v1/receivers/updates` (administrateur) :
`{"firmware_id": 3, "mountpoints": ["EXA"], "not_before_utc": "…", "window_min": 120}` — un ordre par
base (1 à 50), fenêtre de 15 min à 7 jours (défaut 120 min), début entre maintenant et 60 jours.
`409` si la base a déjà un ordre en cours. Chaque ordre émet l'événement
`receiver_update_planned` (document 11) : la station relit au plus tôt.
`GET /api/v1/receivers/updates?mountpoint=…` (opérateur) ; `POST …/{id}/cancel` (administrateur),
possible tant que la station n'a pas commencé (`planned`, `served`).

États : `planned` → `served` (lu par la station) → `downloading` → `running` (tâche écrite, chaîne
arrêtée) → `installed` | `failed` (fichier envoyé, version non confirmée) | `refused` (rien envoyé :
autre produit, récepteur muet, signature, fichier altéré, fenêtre dépassée) ; `cancelled`. Un ordre
`planned`/`served` dont la fenêtre est passée est montré `expired`. Un ordre `served` depuis plus de
30 min, dans sa fenêtre, porte `"stalled": true` (avec `served_at`) : la station le relit sans
commencer — le plus souvent, clé de publication non épinglée. Le hub lève alors l'avertissement
`receiver:update-stalled:<base>` (vérifié chaque minute), résolu dès que l'ordre avance, expire ou
est annulé. `failed` et `refused` lèvent
l'alerte `receiver:update:<base>` ; `installed` la lève et émet `receiver_update_reported`.

## 18.4 Ce que lit la station

`GET /api/v1/station/receiver-update` (portée `receiver:update`, tunnel) : `204`, ou

```json
{ "receiver_update_id": 12, "state": "served",
  "firmware": { "brand": "septentrio", "product": "mosaic-X5", "version": "4.15.0",
                "file_name": "mosaic-x5-4.15.0.suf", "size": 31457280, "sha256": "…", "notes": "",
                "url": "/api/v1/station/receiver-update/12/file",
                "manifest": { … }, "signature": "ed25519:…" },
  "not_before_utc": "…", "not_after_utc": "…", "time_scale": "UTC" }
```

`GET /api/v1/station/receiver-update/{id}/file` : le fichier (reprise par `Range`), à la base visée
seulement, tant que l'ordre est en cours.

## 18.5 Ce que fait la station

Cadence de lecture 600 s (et relecture sur `receiver_update_planned`), seulement si
`receiver_updates = true`. Port du récepteur : `receiver_target` (chemin série ou `tcp:hôte:port`),
sinon l'entrée série de la chaîne décrite par la liaison ; débit `receiver_baud`, sinon celui de
l'entrée. Dans la fenêtre : signature et concordance → `downloading` → fichier vérifié (taille,
SHA-256) → `receiver/<id>-<fichier>` et `receiver/job.json` dans `STATION_BASE_DIR` → `running` →
arrêt (77). Au démarrage suivant, avant les entrées : `job.json` devient `job.running.json`,
la procédure de la marque s'exécute (produit vérifié, version attendue relue), le résultat est
écrit dans `receiver/result-<id>.json` et le journal `firmware.jsonl` (à côté de `station.toml`,
avec `"order": "hub"`) ; le fichier téléchargé est effacé. La station démarre ensuite, rapporte le
résultat (réessais jusqu'à ce que le hub réponde) et le range dans `receiver/history/`. Une
`job.running.json` trouvée au démarrage (coupure pendant l'opération) est rapportée `failed`,
jamais rejouée. Un quart d'heure de grâce après la fenêtre couvre le redémarrage ; au-delà, la
tâche est refusée sans rien envoyer.

La mise à jour peut effacer la configuration non volatile du récepteur : après `installed`, le
propriétaire renvoie son profil (`--apply-profile`) ou vérifie la configuration ; le message du
rapport le rappelle.

`POST /api/v1/station/receiver-update/{id}/report` (portée `receiver:update`, tunnel) :
`{"state": "installed", "before_version": "4.14.10.1", "after_version": "4.15.0", "reason": "…"}` ;
états `downloading`, `running`, `installed`, `failed`, `refused` ; un état final déjà rapporté
rejoué à l'identique rend `200`, un autre `409`.

## 18.6 Essais

- Unitaires : vérification des dépôts (marque, extension, produit de l'en-tête Unicore, version),
  signature et concordance de l'ordre côté station, tâche exécutée au démarrage contre une doublure
  Septentrio (installée, autre produit refusé, fichier altéré refusé, coupure rapportée en échec).
- e2e (`scripts/e2e.sh`, section « firmware du récepteur sur ordre du hub ») : dépôts Septentrio et
  Unicore (UM980 déclaré UM982 refusé, u-blox refusé), Station Master sur SIM2 avec
  `receiver_updates = true` et une doublure Septentrio en TCP, ordre → code 77 → 4.14.10.1 → 9.9.9
  → `installed` au hub et dans l'état local ; paquet Unicore vers ce récepteur → `refused` sans envoi,
  alerte ; second ordre simultané et suppression d'un firmware visé refusés (`409`) ; ordre futur
  annulé.
- **Sur un vrai récepteur** : jamais sans l'accord et la présence du propriétaire ; premier essai
  Septentrio sur le banc de la station d'essai (format exact de `lif, Identification` à confirmer), Unicore sur un
  UM980 de banc (redémarrage par `RESET` logiciel, invites du chargeur à confirmer).
