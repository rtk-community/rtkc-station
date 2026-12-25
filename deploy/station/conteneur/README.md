# Station de RTK Community en conteneur (Raspberry Pi, Teltonika RUTC, tout hôte Docker)

Pour une base « routeur seul » (Teltonika RUTC40/41/42/50, Docker en paquet RutOS) ou pour
essayer sur un Raspberry Pi 5 avec Docker, qui a la même architecture (arm64). Pas de docker
compose ni d'udev nécessaires : le script tourne sous le `sh` de BusyBox.

| Fichier | Rôle |
| --- | --- |
| `test-image.py` | construit la Station et contrôle l’assistant sans récepteur |
| `start-station.sh` | crée le conteneur ; choisit chaque récepteur par numéro de série ou port USB physique |
| `station.env.example` | réglages du script (dossier persistant, récepteurs, port) |
| `test-start-station.sh` | essais du choix des récepteurs sur un faux sysfs |

## Pourquoi pas `/dev/ttyUSB0`

Après un redémarrage d'un hub USB, les noms `ttyUSB*` / `ttyACM*` se redistribuent : une base peut
alors lire le récepteur d'une autre. `start-station.sh` désigne donc chaque récepteur par ce qui ne
change pas, et refuse une désignation qui correspond à plusieurs ports :

- `serial:<numéro>` : numéro de série USB (récepteur ou convertisseur FTDI) ;
- `port:<chemin>` : port USB physique (`port:1-1.3`), pour les convertisseurs sans numéro (CH340) ;
- `port:<chemin>:<interface>` quand un récepteur présente plusieurs ports série.

`start-station.sh --list` affiche les ports vus avec leur numéro et leur port USB.
`start-station.sh --check`, lancé chaque minute par cron, recrée le conteneur si un récepteur a
changé de port ou si le conteneur est arrêté.

## Construire et vérifier l’image

Lancer manuellement `python3 deploy/station/conteneur/test-image.py` depuis la racine du
dépôt Station, avec Docker et Compose v2. Aucun flux d’intégration continue ne lance cet essai.
Il lit la configuration de Compose sans démarrer le service. Il construit une image sans nom
ni étiquette et la démarre par son identifiant, avec deux dossiers temporaires, sans réseau
externe, périphérique ni port publié. La construction demande un accès au réseau pour télécharger
la base Debian et ses paquets. Le lanceur et l’assistant s’exécutent sous l’UID 10002.

La base Debian est épinglée par empreinte. Les versions des paquets installés par `apt`
ne sont pas figées. La construction utilise encore `oracle/crates/charte/` et
`oracle/crates/station-core/src/ui/` pour la charte et l’ancienne interface.

Pour préparer l’archive destinée à un hôte ARM64, employer un constructeur compatible ARM64
et lancer les deux commandes suivantes à la racine du dépôt.

```sh
docker buildx build --platform linux/arm64 --load -f deploy/docker/station.Dockerfile -t rtkc-station:latest .
docker save rtkc-station:latest | gzip > rtkc-station-arm64.tar.gz
```

Sur l’hôte de destination, les dossiers `config` et `data` du répertoire `STATION_DATA`
doivent être accessibles en écriture à l’UID 10002. Préparer ces deux dossiers avant le
premier démarrage, avec les droits `0700`.

## Essai local sur un Raspberry Pi 5

1. Docker sur le Pi (`curl -fsSL https://get.docker.com | sh`, ou le paquet de la distribution).
2. `start-station.sh` attend par défaut l’image `rtkc-station:latest`. Sur le Pi, la construire
   depuis la racine du dépôt avec la commande suivante.

   ```sh
   docker build -f deploy/docker/station.Dockerfile -t rtkc-station:latest .
   ```

   Si elle a été construite ailleurs, charger l’archive avec
   `gunzip -c rtkc-station-arm64.tar.gz | docker load`.
3. Brancher un **récepteur libre** : un port série ne se lit que par un seul programme ; deux
   lecteurs se partagent les octets et chacun reçoit un flux haché. Sans récepteur libre, prendre
   une entrée `tcp` dans `station.toml`, vers la sortie `tcp_server` d'une autre Station de RTK Community,
   sans `STATION_RECEIVERS`.
4. Copier `station.env.example` en `station.env`, mettre `STATION_DATA` (p. ex. `/srv/rtkc`)
   et `STATION_RECEIVERS` d'après `--list`. Avant de lancer le script, préparer les deux dossiers
   avec la valeur de `STATION_DATA` choisie dans `station.env`. Sinon, le script les crée
   avec le compte qui le lance.

   ```sh
   STATION_DATA=/srv/rtkc
   sudo install -d -o 10002 -m 0700 "$STATION_DATA/config" "$STATION_DATA/data"
   ```

5. `sh start-station.sh` ; ouvrir `http://<pi>:8080` : sans `station.toml`, l'assistant de mise en
   route démarre (code dans `docker logs rtkc-station`).
6. Sortie NTRIP vers un **mountpoint d'essai** du hub (créé par l'exploitant), jamais vers un
   mountpoint en service.
7. Essais utiles :
   - débrancher et rebrancher le récepteur sur un autre port, ou couper le hub USB : `--check`
     doit recréer le conteneur sur le bon récepteur ;
   - si l'essai relaie (entrée `tcp`) un récepteur déjà publié sous un autre mountpoint, l'alerte
     `qc:duplicate` du hub doit se lever au bout de trois minutes (contrôle de l'alerte) ;
   - redémarrer le Pi : le conteneur repart seul (`--restart unless-stopped`).

## Sur un Teltonika RUTC

1. Paquet Docker (System → Package Manager) ; support de stockage **ext4** (FAT32 et exFAT
   refusés) ; données Docker déportées dessus (réglage « Data directory » de Docker dans RutOS).
2. Copier sur le support : l'archive de l'image, `start-station.sh`, `station.env` ; puis
   `gunzip -c rtkc-station-arm64.tar.gz | docker load`.
   Avant le premier lancement, préparer les deux dossiers en tant que root. Reprendre le chemin
   choisi dans `station.env`. Sinon, `start-station.sh` les crée sous le compte qui le lance.

   ```sh
   STATION_DATA=/mnt/mmcblk0p3/rtkc
   mkdir -p "$STATION_DATA/config" "$STATION_DATA/data"
   chown 10002 "$STATION_DATA/config" "$STATION_DATA/data"
   chmod 0700 "$STATION_DATA/config" "$STATION_DATA/data"
   ```

3. `sh start-station.sh` une fois, puis :
   - au démarrage : System → Maintenance → Custom scripts : `sh /mnt/<support>/start-station.sh` ;
   - reprise après un redémarrage USB : `* * * * * sh /mnt/<support>/start-station.sh --check`
     dans la crontab.
4. Interface de la station par VPN seulement (WireGuard du routeur) : ne pas ouvrir le port 8080
   sur le réseau mobile.
5. Un hub USB est nécessaire si une clé occupe le port USB du routeur.

## Sécurité du conteneur

Système de fichiers en lecture seule, aucune capacité Linux, pas d'élévation de droits ; seuls les
ports série désignés, `config/` et `data/` sont partagés. Le conteneur reçoit le groupe propriétaire
de chaque port série (`--group-add`) pour pouvoir le lire sans tourner en root.

## Mises à jour par le hub (OTA)

Le point d'entrée de l'image est le lanceur `station-launcher.sh` (contrat 17). Quand un plan de
mise à jour du hub vise la station, la nouvelle version est vérifiée (taille, SHA-256, signature
Ed25519 du hub) puis posée dans `data/bin/<version>/` ; le conteneur s'arrête avec le code 75 et
`--restart unless-stopped` le relance sur cette version. Si elle ne se confirme pas auprès du hub
en 5 min (ou après 3 démarrages), le lanceur revient à la précédente. Le système de fichiers reste
en lecture seule : seul `data/` change. Une nouvelle image (`docker load` puis `start-station.sh`)
reprend toujours la main sur une version poussée par le hub. Les binaires à publier pour ces
conteneurs sont ceux de l'image, liés à la glibc : architecture `aarch64-gnu` (Raspberry Pi,
RUTC) ou `x86_64-gnu`. Pour désactiver : `update = false` dans la section `[hub]` de `station.toml`.
Le code de sortie 76 (correction de coordonnée appliquée depuis l'interface, `station.toml`
réécrit dans `data/`) relance de même le conteneur, comme le code 77 (mise à jour du firmware du
récepteur sur ordre du hub, contrat 18 : le fichier attend dans `data/receiver/`, exécuté au
démarrage avant l'ouverture du port).

## Sauvegarde chiffrée (`[backup]`)

La station sauvegarde `station.toml`, `secrets/` et ses journaux dans `data/` (ou `dir`, un
dossier à partager avec le conteneur, par exemple une clé USB montée sur l'hôte : `-v
/media/usb/rtkc:/media/usb/rtkc`). L'image ne contient pas rclone : pour un dépôt
distant, faire copier `dir` par l'hôte (rclone ou rsync sur un minuteur), ou faire tourner la
station hors conteneur. Les archives sont chiffrées par age vers la clé publique du propriétaire
avant d'atteindre `dir` : la copie par l'hôte ne voit rien en clair.
