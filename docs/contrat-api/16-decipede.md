# 16 — Stations Decipede

**La configuration et la télémétrie des Decipede par le hub ne sont pas encore proposées : elles sont éteintes
d'origine.** Une Decipede se branche comme une base NTRIP ordinaire (adresse du caster, point de montage,
identifiants, donnés par la configuration signée de son propre réseau), ou comme un rover NTRIP ordinaire.

La suite décrit ce que fait le hub quand `HUB_DECIPEDE=on` est dans `.env`, ou quand il a déjà un jeton de réseau
(16.1). Autrement, un premier jeton est refusé (`403 feature_disabled`), la page **Bases › Decipede** n'est ni au
menu ni dans l'Index, et les quatre routes du firmware répondent 404 sans détail, comme pour un mauvais jeton.

Decipede (https://github.com/philippebourcier/decipede) est un firmware de station de base
(carte RP2350 et récepteur GNSS) qui n'a pas de serveur : il va chercher sa configuration à une URL fixée dans
le firmware (`CONFIG_URL?b=<identifiant>`), envoie sa télémétrie à `telemetry_url` et ses mises à
jour à `firmware_url`, toutes deux lues dans la configuration. Ce document décrit comment le hub
tient ces trois rôles pour qu'une station Decipede soit une base de premier rang du réseau,
sans toucher au firmware.

## 16.1 Identité, secret de réseau, appairage

- **Identifiant matériel** : l'identifiant 64 bits de la puce RP2350 en hexadécimal (16
  caractères, minuscules), paramètre `b` de chaque requête. Il n'est pas un secret.
- **Secret de réseau** : le firmware ne porte aucun secret par appareil ; il porte `CONFIG_URL`,
  identique pour tout un réseau (`provision/device.env`). Le hub y met un jeton :
  `https://<hub>/api/v1/decipede/<jeton>/config.json`. Le jeton (32 caractères, aléatoire) est
  créé par un administrateur (`POST /api/v1/decipede/network`), **affiché une seule fois**, stocké
  haché (argon2). Il peut être renouvelé ; l'ancien reste valable `grace_h` heures (défaut 48)
  pour laisser les stations télécharger la nouvelle configuration, qui ne contient pas le jeton.
- **Jeton déjà créé** : il marche et se renouvelle même si `HUB_DECIPEDE` est éteint ; rien n'est effacé ni changé.
- **Appairage** : une station inconnue qui se présente avec un bon jeton est **enregistrée comme
  vue** (`decipede_seen` : identifiant, première et dernière vue, adresse, version annoncée) et
  reçoit 404 `not_paired`. Un administrateur l'associe à une base (`PATCH /api/v1/bases/{mp}` avec
  `decipede_id`, ou le bouton « Associer » du back-office sur la liste des stations vues). Un
  identifiant n'est associé qu'à une base ; la base porte le type de station `decipede`.
- Sans jeton valable : 404 sans indice (ni la station ni l'URL ne sont confirmées), journal
  d'accès seulement.

## 16.2 `GET /api/v1/decipede/{jeton}/config.json?b=<id>`

Réponse 200 `application/json`, **moins de 4 096 octets** (limite du firmware), clés de Decipede :

| Clé | Valeur du hub |
| --- | --- |
| `ntrip_server`, `ntrip_port` | hôte public du caster (`HUB_PUBLIC_CASTER_HOST`, sinon l'hôte de `HUB_PUBLIC_URL`), 2101 |
| `ntrip_mountpoint`, `ntrip_user`, `ntrip_password` | mountpoint de la base ; identifiants de **source** de la base (émis par le hub à la création, jamais recopiés ailleurs) |
| `telemetry_url` | `https://<hub>/api/v1/decipede/<jeton>/telemetry?b=<id>` |
| `firmware_url` | `https://<hub>/api/v1/decipede/<jeton>/firmware.json` si un manifeste est publié, sinon absente |
| `base_mode`, `base_lat`, `base_lon`, `base_alt` | `fixed` + la **référence contrôlée** de la base, **ramenée à l'antenne** (ellipsoïdales, altitude ellipsoïdale), quand elle existe : saisie, donnée à la création, moyenne PPP ou levé adopté, alignement sur le réseau, correction automatique ; sinon `time` avec `base_duration` 300 et `base_pdop` 2. Une position lue dans la 1005 de la base ne suffit pas, ni un repère au sol sans hauteur d'antenne sûre ([détail](https://github.com/rtk-community/rtkc-hub/blob/main/docs/hub-c/point-reference.md#bases-decipede)) |
| `rtcm_interval` | 1 |
| `signal_group` | 2 (défaut du firmware ; réglable par base) |
| `ota_interval_h`, `download_jitter_s`, `maint_window` | 6, 3600, `02:00-04:00` (réglables par réseau) |
| `ntp_server` | selon la base (défaut `false`) |

Les clés que le hub ne gère pas ne sont pas envoyées (le firmware garde ses valeurs). `ETag` =
empreinte du corps ; `If-None-Match` → 304. Chaque livraison est journalisée (identifiant,
génération de référence servie) : la fiche de base montre « configuration servie à … ».

`GET /bases` et `GET /bases/{mp}` portent, pour une base Decipede, `decipede_position` : `mode` (`fixed` ou `time`),
ce que le hub donnera à la prochaine demande, et `reason` si c'est `time` : `no_reference` (pas de position),
`not_checked` (position lue dans le flux, non contrôlée) ou `antenna_height` (repère au sol, hauteur d'antenne
absente ou incertaine). Sinon `reason` vaut `null`.

## 16.3 `POST /api/v1/decipede/{jeton}/telemetry?b=<id>`

Corps : l'objet JSON du firmware (`hw`, `fw`, `um980_fw`, `ts`, `temperature`, `humidity`,
`agc_l1`, `agc_l2`, `agc_l5`, `rms_max_delta`, `pitch_delta`, `roll_delta`, `pps`, `rtk_stat`,
`gnss_resets`), ≤ 8 Kio. Réponse 202 `{"accepted": true}`. Le hub la range comme une télémétrie de
station (document 12, table `telemetry`) sous la forme :

```json
{"api_version": 1, "mountpoint": "…", "observed_at_utc": "…", "time_scale": "UTC",
 "station": {"kind": "decipede", "hw": "…", "fw": "…"},
 "host": {"temperature_c": 41.2, "humidity_pct": 38.0},
 "receiver": {"model": "UM980", "firmware": "…", "resets": 0, "rtk_stat": "…", "pps": true,
              "agc": {"l1": …, "l2": …, "l5": …}},
 "antenna": {"imu": {"rms_max_delta": …, "pitch_delta_deg": …, "roll_delta_deg": …}}}
```

La réponse 202 signale deux constats. Chacun ouvre un avertissement pour la base.

- **Inclinaison** (`antenna_tilt_changed`) quand la variation absolue de tangage ou de
  roulis dépasse le seuil réglé (0,5° par défaut). Le retour sous ce seuil ne ferme
  pas à lui seul l’alerte.
- **PPS** (`pps_lost`) quand `pps` vaut faux. Une mesure à vrai ferme l’alerte.
  L’absence du champ laisse son état inchangé.

Si l’horodatage sort de la fenêtre admise pour les Stations, le Hub date le relevé à réception.

Pas d'`Idempotency-Key` côté firmware : la clé de rejeu est (`id`, `ts`) ; un doublon reçoit 202 sans
nouvelle ligne quand l’heure transmise est admise. Cette garantie ne couvre pas une date remplacée par l’heure de réception.

## 16.4 `GET /api/v1/decipede/{jeton}/firmware.json`

Manifeste OTA du firmware (`rp2350` et/ou `um980` : `version`, `url`, `size`, `sha256`) lu dans
`HUB_DECIPEDE_DIR/firmware.json` ; les images sont servies depuis le même dossier
(`…/firmware/<fichier>`), avec `ETag` et `Content-Length`. Le hub **ne construit pas** le firmware :
l'administrateur dépose l'image et le manifeste (ou `rtkc-hub decipede publish <uf2>` qui
calcule taille et SHA-256). Chaque téléchargement est journalisé par identifiant ; la fiche de base
montre la version annoncée (`fw` de la télémétrie) contre la version publiée.

## 16.5 Back-office et API d'administration

- `POST /api/v1/decipede/network` (admin) : crée ou renouvelle le jeton ; réponse `{"config_url":
  "…", "note": "affiché une seule fois"}`. Sans jeton à renouveler et sans `HUB_DECIPEDE=on` : `403 feature_disabled`.
- `GET /api/v1/me` porte `decipede` quand la page est proposée : `{"creation": true}` si `HUB_DECIPEDE=on`, `false` si
  seul un jeton déjà créé la garde.
- `GET /api/v1/decipede/seen` (opérateur) : stations vues non associées ; `DELETE …/seen/{id}`.
- `PATCH /api/v1/bases/{mp}` : `decipede_id` (associer), `null` (dissocier) ; `decipede` :
  `{"signal_group": 2, "ntp_server": false, "tilt_alarm_deg": 0.5}`.
- Fiche de base : type « station Decipede », dernière configuration servie, télémétrie (AGC par
  bande, inclinaison, PPS, température), version du firmware, bouton « Associer / Dissocier ».

## 16.6 Sécurité

- Tout passe en HTTPS, sur l'écouteur TLS du hub (`HUB_TLS_BIND`, AC propre au hub) ; le firmware
  vérifie le certificat avec `provision/ca.pem` = `GET /api/v1/station-ca`. `CONFIG_URL`,
  `telemetry_url` et `firmware_url` désignent `HUB_DECIPEDE_URL`, sinon
  `https://<première adresse de HUB_TLS_SANS hors boucle locale et tunnel>:<HUB_TLS_PORT, sinon port de HUB_TLS_BIND>`.
- Le firmware retombe en HTTP pour `config.json` après trois échecs TLS (`src/config.c`) : le hub
  **ne sert rien en HTTP** sur les quatre routes du firmware (404 muet, comme un mauvais jeton),
  sauf depuis la boucle locale (essais) ou si `HUB_STATION_HTTP=any`. Le repli lui-même expose
  l'URL (donc le jeton) et, chez un serveur qui répondrait sur le port 80, la configuration.
- Le mot de passe de source n'est donné qu'à la station associée, par le jeton de réseau ; il est
  renouvelable depuis la fiche de base (la configuration suivante le porte).
- Le jeton de réseau n'ouvre rien d'autre que ces trois chemins.
- Journal : toute configuration servie, toute télémétrie refusée, tout téléchargement de firmware.

## 16.7 Essais

- `gnss-sim decipede <config_url> <id>` : simule une station (télécharge la configuration, pousse
  MSM7 au caster avec les identifiants reçus, envoie une télémétrie, vérifie le manifeste) ; e2e :
  station vue → associée → configurée → base active avec télémétrie et constat `antenna_tilt_changed`
  provoqué.
- `make -C c/rtkc-hub essai-decipede-attente` : hub neuf, interrupteur allumé, hub qui a déjà un jeton (redémarré) ;
  API, menu, Index et page en français et en anglais.
