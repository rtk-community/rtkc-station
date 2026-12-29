# Station de RTK Community en conteneur (Raspberry Pi, Teltonika RUTC, tout hôte Docker)

Pour une base « routeur seul » (Teltonika RUTC40/41/42/50, Docker en paquet RutOS) ou pour
essayer sur un Raspberry Pi 5 avec Docker, qui a la même architecture (arm64). Pas de docker
compose ni d'udev nécessaires : le script tourne sous le `sh` de BusyBox.

| Fichier | Rôle |
| --- | --- |
| `build-image.sh` | construit l'image (arm64 par défaut) et l'enregistre en `.tar.gz` |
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

## Essai local sur un Raspberry Pi 5

1. Docker sur le Pi (`curl -fsSL https://get.docker.com | sh`, ou le paquet de la distribution).
2. Dans le dépôt : `sh deploy/station/conteneur/build-image.sh` (10 à 20 min la première fois),
   puis `gunzip -c rtkc-station-arm64.tar.gz | docker load` sur l'hôte d'essai s'il est autre.
3. Brancher un **récepteur libre** : un port série ne se lit que par un seul programme ; deux
   lecteurs se partagent les octets et chacun reçoit un flux haché. Sans récepteur libre, prendre
   une entrée `tcp` dans `station.toml`, vers la sortie `tcp_server` d'une autre Station de RTK Community
   (une autre machine), sans `STATION_RECEIVERS`.
4. Copier `station.env.example` en `station.env`, mettre `STATION_DATA` (p. ex. `/srv/rtkc`)
   et `STATION_RECEIVERS` d'après `--list`.
5. Lancer `sh start-station.sh` et ouvrir `http://<pi>:8080` sur un réseau de confiance.
   Dans la version de développement, l’Accueil s’ouvre directement. Une Station neuve
   écoute le port série partagé sous `/dev/ttyGNSS`. Dès que le récepteur fournit des
   mesures, elle l’ajoute et démarre l’enregistrement quotidien. En TCP, choisir
   **Ajouter à la main**. Voir [l’installation et le retour à une ancienne image](../../../docs/station/INSTALLATION.md#docker-et-retour-à-une-ancienne-version).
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
3. `sh start-station.sh` une fois, puis :
   - au démarrage : System → Maintenance → Custom scripts : `sh /mnt/<support>/start-station.sh` ;
   - reprise après un redémarrage USB : `* * * * * sh /mnt/<support>/start-station.sh --check`
     dans la crontab.
4. Interface de la station par VPN seulement (WireGuard du routeur) : ne pas ouvrir le port 8080
   sur le réseau mobile.
5. Un hub USB est nécessaire si une clé occupe le port USB du routeur.

## Sécurité du conteneur

**Choisir le mot de passe de la page.** Docker peut remplacer l’adresse du visiteur par la
sienne : dans un conteneur, la Station ne prend donc personne pour un appareil du réseau local, et
tout changement demande une connexion. Choisir le premier mot de passe avec
`docker exec -it <conteneur> rtkc-station --reset-password`, puis relancer le conteneur
(`docker restart <conteneur>`). Pour garder l’accès libre d’un réseau
de confiance, le déclarer dans `station.env` (`STATION_LOCAL_NETWORKS=192.168.1.0/24`) ou avec `docker run -e`, seulement si le port
n’est ouvert à personne d’autre. Conserver le port 8080 fermé sur Internet.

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

`docker stop` attend la fin de l'écriture du firmware d'un récepteur, 30 min au plus
(`--stop-timeout`). `start-station.sh`, lui, remplace le conteneur sans attendre, et `--check` aussi
quand un récepteur change de port : ne pas le lancer, et suspendre la ligne de la crontab, pendant une
mise à jour du firmware d'un récepteur.

## Sauvegarde chiffrée (`[backup]`)

La station sauvegarde `station.toml`, `secrets/` et ses journaux dans `data/` (ou `dir`, un
dossier à partager avec le conteneur, par exemple une clé USB montée sur l'hôte : `-v
/media/usb/rtkc:/media/usb/rtkc`). L'image ne contient pas rclone : pour un dépôt
distant, faire copier `dir` par l'hôte (rclone ou rsync sur un minuteur), ou faire tourner la
station hors conteneur. Les archives sont chiffrées par age vers la clé publique du propriétaire
avant d'atteindre `dir` : la copie par l'hôte ne voit rien en clair.
