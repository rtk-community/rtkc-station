# Installer Station de RTK Community (et remplacer RTKBase)

Pour toute machine Linux avec systemd : Raspberry Pi (64 ou 32 bits ; pas de paquet pour les Pi 1,
Zero et Zero W, en `armv6l`), PC, serveur, Debian, Ubuntu, Raspberry Pi OS, Armbian, Fedora. Sans systemd (routeur, NAS) : l'image Docker,
`deploy/station/conteneur/`.

## 1. Installation neuve

```sh
curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/main/deploy/station/install.sh
less install.sh            # le lire avant de le lancer
sudo bash install.sh --version 1.0.0-rc.2
```

Il n'y a pas encore de version définitive : sans `--version`, le script ne trouve rien. La
commande donne donc le numéro de la version candidate publiée.

Puis ouvrir `http://<adresse de la machine>:8080` depuis un appareil du même réseau. Le mot de passe
d'une Station neuve est `admin` ; « Commencer à neuf » ouvre l'assistant de mise en route, qui demande
le récepteur, la position et le caster. « J'ai déjà un fichier de réglages » reprend à la place un
fichier téléchargé depuis une Station (Système › Sauvegardes) ou un `settings.conf` de RTKBase, après un
aperçu ([guide](../guides/sauvegarde-station.md)).

Avec la **1.0.0-rc.2**, publiée avant ce changement, l'assistant demande à la place un code : le script
l'affiche à la fin, et il est dans le journal (`sudo journalctl -u rtkc-station`). Elle ne propose pas
encore de reprendre un fichier.

- `admin` n'est accepté que depuis le réseau local. Si votre réseau donne des adresses IPv6
  publiques, ouvrez la page par l'adresse IPv4 de la machine.
- L'assistant s'ouvre par l'adresse IP ou par un nom en `.local`, et non par un autre nom, comme
  `station.lan`.
- Le mot de passe se change dans Système › Machine, carte « Mots de passe ». La page rappelle qu'il
  est encore d'origine, sans rien bloquer.
- **Changez le mot de passe avant de rendre la page accessible par Internet.** Téléchargez vos réglages
  depuis le réseau local : la page est en HTTP et le fichier contient des mots de passe.
- La Station ne peut pas reconnaître un relais ou un tunnel qui n'annonce rien dans ses en-têtes, ni
  une box ou un Docker qui remplace l'adresse du visiteur par la sienne : `admin` y est accepté.

**Récepteur neuf** (un ZED-F9P sorti de sa boîte, qui n'émet que du NMEA) : après « Écouter le
récepteur », le volet **Configurer mon récepteur** le règle sans SSH ni u-center. Choisir le
modèle (u-blox F9P/X20P en données brutes, conseillé : la station convertit elle-même, comme
RTKBase ; ou RTCM 3 natif pour u-blox, UM980/UM982, mosaic) et le port du récepteur où arrive le
câble (USB, UART1, UART2). « Voir ce qui sera envoyé » montre les commandes et, pour u-blox, les
valeurs en vigueur relues (UBX-CFG-VALGET, lecture seule) à côté des valeurs voulues. Rien ne
part sans la case « J'ai lu les commandes… » : envoi commande par commande avec accusé, arrêt au
premier refus, puis lecture de la sortie (mesures RXM-RAWX, ou MSM et 1005). Sans « Graver »,
couper l'alimentation du récepteur défait l'essai ; pour u-blox, les valeurs d'avant sont
gardées (`ubx-config-avant-<date>.json`) et « Revenir aux réglages d'avant » les renvoie. Un
mosaic en firmware 4.15 ou plus récent demande son utilisateur (gardé, si on le veut, dans
`secrets/septentrio-login`). Un F9P relié par un port série à 38 400 bauds (réglage d'usine de
l'UART1) ne peut pas débiter les données brutes : la case « Passer le port du récepteur à
115 200 bauds » envoie le changement de débit en dernier, puis rouvre le port à ce débit pour la
vérification (le retour arrière laisse ce débit).

Le script télécharge le binaire statique de la version publiée pour l'architecture de la machine.
Avant de l'installer, il vérifie la signature du fichier `SHA256SUMS` de la publication
(`SHA256SUMS.sig`, Ed25519) avec la clé de publication écrite dans le script, puis l'empreinte
SHA-256 du paquet. Signature absente ou fausse : il s'arrête, rien n'est installé. Il faut
`openssl` 3 sur la machine (Raspberry Pi OS 12 « Bookworm », Debian 12, Ubuntu 24.04) ; s'il
manque, le script le dit. `bash install.sh --verifier <archive>` fait cette vérification seule,
sans rien installer, sur un paquet déjà téléchargé
([marche à suivre](../publication.md#5-vérifier-un-paquet-téléchargé)). Sauf avec `--sans-pare-feu`, il
télécharge aussi l'outil du pare-feu de la machine, à une révision figée du dépôt du hub (jamais sa
branche `main`), et vérifie son empreinte SHA-256, écrite dans le script, avant de le lancer ; une
empreinte fausse ou un téléchargement impossible arrêtent l'installation avant qu'elle ne touche au
système.
Il crée le compte système `rtkc` (groupe `dialout`, rien d'autre), les dossiers
`/etc/rtkc-station` (configuration, mots de passe en `secrets/`, mode 0600) et
`/var/lib/rtkc-station`, et le service `rtkc-station` durci (système de fichiers en
lecture seule hors de ces deux dossiers, aucun privilège).

| Option | Effet |
| --- | --- |
| `--edition station\|master` | ancienne option, inutile, acceptée pour les scripts existants : la Station unique a toutes ses fonctions d'origine (jusqu'à 4 récepteurs, entrées de secours, serveur TCP, fichiers RTCM), un seul récepteur au départ |
| `--version X.Y.Z` | une version précise, candidate comprise (`X.Y.Z-rc.N`) ; défaut : la dernière version définitive |
| `--verifier <archive>` | ne fait que vérifier un paquet publié déjà téléchargé (signature, puis empreinte) ; rien n'est installé, `sudo` inutile |
| `--binary <fichier>` | hors ligne : binaire copié sur la machine. Seule dérogation à la signature : le script ne vérifie alors ni signature ni empreinte ; à réserver à un programme construit sur place ou sorti d'un paquet déjà vérifié |
| `--from-source` | construction sur place de la Station C (gcc 14 ou clang 18, make, libevent, OpenSSL, zlib, proposés par apt s'ils manquent ; gcc 14 n'existe qu'à partir de Debian 13 ou Ubuntu 24.04 ; quelques minutes sur un Pi) |
| `--listen 0.0.0.0:8080` | adresse IP et port (1 à 65535) de l'interface ; avec `--replace-rtkbase`, écrits dans la configuration reprise (`[api] listen`) |
| `--yes` | sans question (déploiement en série) |

Ressources : 20 Mo de mémoire pour relayer un récepteur multiconstellation vers trois casters ;
un Raspberry Pi de 1 Go suffit.

## 2. Remplacer RTKBase

**Vous venez de RTKBase ? Récupérez d'abord `settings.conf` : flasher efface la carte.** Une Station neuve
le reprend au premier écran, « J'ai déjà un fichier de réglages ». Sur la même machine, sans changer de
carte :

```sh
sudo bash install.sh --version 1.0.0-rc.2 --replace-rtkbase
```

Le numéro est nécessaire tant qu'il n'y a pas de version définitive (§ 1).

1. Le script trouve `settings.conf` de RTKBase et en reprend le port série du récepteur (sous son
   nom stable `/dev/serial/by-id/…`), le débit, la position de la base, l'antenne et le
   récepteur déclarés, les casters NTRIP A et B **en service** (adresse, port, point de montage,
   mot de passe ; NTRIP 1 comme `str2str`). Le serveur RTCM local et l'enregistrement passent à
   la Station (toutes fonctions d'origine) ; ce qui ne peut pas être repris est signalé.
2. La configuration est **vérifiée avant** d'arrêter quoi que ce soit.
3. Après confirmation, les services RTKBase sont arrêtés et désactivés, **pas désinstallés** ; la
   liste est gardée dans `/var/lib/rtkc-station-rtkbase/services.before`, écrite avant le premier
   arrêt.
4. La station démarre. Si elle ne reçoit pas le récepteur dans les 60 s, ou si le script s'arrête
   avant (Ctrl-C et session coupée compris), **retour automatique à RTKBase**. Après une coupure
   de courant pendant la reprise, lancer `sudo bash install.sh --rollback`.

Retour à RTKBase à tout moment : `sudo bash install.sh --rollback`.

`--replace-rtkbase` ne sert **qu'une fois**. Relancé quand RTKBase est déjà remplacé, il est refusé
et rien ne change : pour mettre à jour la station, voir § 4. Il est aussi refusé si aucun service
RTKBase n'est en service, ou si aucun caster de RTKBase n'est activé alors que la station en a (un
serveur RTCM ou un enregistrement seul n'est pas un caster).
Après un retour à RTKBase, une nouvelle reprise est possible : elle repart des réglages de RTKBase,
et l'ancienne configuration de la station reste à côté (`station.toml.<numéro>.bak`).

Si un service de RTKBase ne se relance pas au retour, le script le nomme. Le réparer (`sudo systemctl
unmask <service>` s'il est masqué), ou, s'il n'existe plus, retirer sa ligne de
`/var/lib/rtkc-station-rtkbase/services.before` ; puis relancer `sudo bash install.sh --rollback`.
Tant que ce retour est incomplet, une nouvelle reprise est refusée.

### Le format du récepteur

RTKBase lit souvent le format propre du récepteur (UBX, SBF, Unicore) et le convertit en RTCM
avec `str2str`. Station de RTK Community lit le **RTCM 3**, et convertit elle-même, depuis le 5/11,
l'**UBX** brut d'un u-blox (RXM-RAWX, RXM-SFRBX) et le **SBF** d'un Septentrio (MeasEpoch et
trames de navigation brutes), tels que RTKBase règle ces récepteurs : la reprise les signale sans
s'arrêter, rien n'est changé dans le récepteur. Pour un autre format (Unicore brut…), la reprise
s'arrête (code 3), RTKBase reste en service, et il faut d'abord régler le récepteur en sortie
RTCM 3 (MSM, 1005, éphémérides) :

```sh
rtkc-station --print-profile ublox_x20p        # ou ublox_brut, unicore_um980, septentrio_mosaic
```

affiche les commandes, sans rien envoyer. Les appliquer avec l'outil du constructeur (u-center,
UPrecise, interface web du mosaic), ou par la station elle-même (jalon 5, fait le 3/11) :

```sh
rtkc-station --apply-profile unicore_um980 --device /dev/serial/by-id/… --port uart2
```

Les commandes sont affichées puis envoyées après « oui » (ou `--yes`), une par une : chacune
attend son accusé (UBX-ACK-ACK, `response: OK`, `$R:`), l'envoi s'arrête au premier refus ou
silence (code 4), puis la sortie est lue douze secondes pour vérifier les MSM et la 1005 attendus
(code 5 s'il en manque). Un port déjà ouvert par un autre programme est refusé (`--force` pour
passer outre). Sans `--persist`, rien n'est gravé : couper l'alimentation du récepteur défait
l'essai. Les clés u-blox, commandes Unicore et groupes Septentrio marqués « à confirmer » le
restent : aucun n'a été envoyé à un vrai récepteur ; faites le premier envoi en restant sur place. Puis relancer la reprise
avec `--rtcm-ready <identité>` (voir § 6).

## 3. Plusieurs récepteurs sur une antenne

**Par défaut, une installation neuve prend UN seul récepteur.** Il n'y a plus de mode simple ou pro :
jusqu'à 4 récepteurs, l'enregistrement horaire, l'entrée de secours et le contrôle croisé sont
disponibles d'origine. Un récepteur branché en plus est **proposé** dans Réglages, jamais ajouté tout
seul : le rôle de chacun se choisit à la main. Une ancienne Station Master (ou Station simple) garde
tous ses réglages ; une ancienne clé `mode` de `station.toml` est acceptée et ignorée.

Une chaîne `[[pipeline]]` par récepteur, chacune avec son port série stable, et le même
`antenna_group` dans `[pipeline.station]` : la station les compare en continu et signale un
récepteur lu deux fois, une bande affaiblie (port du séparateur, jarretière) ou des satellites
manquants. Rien n'est coupé ni basculé automatiquement.

Depuis la page de la station, la section **Réglages** permet aussi d'ajouter un récepteur (port
libre détecté ou adresse TCP) et ses casters, sans toucher au fichier ; voir le manuel, § 14.

Le script installe aussi le service système `rtkc-station-power` : il exécute les demandes de
redémarrage ou d'extinction de la machine faites depuis la page (section Système, code d'action),
sans donner de privilège à la station.

Arrêt et relance du service (`systemctl stop`, `systemctl restart`, relance depuis la page) : un envoi
RINEX par rclone en cours est coupé, puis repris au démarrage suivant. Pendant l'écriture du firmware
d'un récepteur (depuis la page, ou sur ordre du hub au démarrage), l'arrêt attend la fin de l'écriture
(quelques minutes, davantage par un port série lent) et la page refuse tout réglage qui redémarre la
station. Ne pas couper l'alimentation pendant ce temps.

En conteneur, Docker tue le programme 10 s après la demande d'arrêt si rien d'autre n'est réglé, même
pendant l'écriture. `deploy/station/docker-compose.yml` (`stop_grace_period`) et
`deploy/station/conteneur/start-station.sh` (`--stop-timeout`) laissent 30 min ; un conteneur déjà créé
garde son ancien délai jusqu'à ce qu'il soit recréé. Avec un autre fichier ou un `docker run` écrit à la
main, donner ce délai soi-même.

### Fichiers enregistrés

Un fichier RINEX publié n'est jamais remplacé par un autre enregistrement. Une même heure (ou un même
jour) peut donc avoir plusieurs fichiers : `…_01H_…` puis `…_01H-2_…`, `…_01H-3_…`. Une nouvelle partie
commence quand le numéro de station du flux change, quand l'antenne déclarée change (type, numéro de
série, hauteur), quand une base voisine prend le relais ou le rend, ou quand la Station reprend une heure
déjà publiée. Pendant un secours par une base voisine, le fichier porte l'antenne et la position de cette
base ; ce qu'elle ne déclare pas reste vide. Déclarer une antenne pour la première
fois ne coupe rien : la partie en cours la prend en entier. Les noms avec `-2` ne suivent pas la
convention de l'IGS : renommer ou assembler ces fichiers avant de les donner à un service qui l'exige.

Rien n'est publié tant que l'heure de la machine n'est pas sûre (système synchronisé, ou éphémérides du
récepteur en accord avec l'horloge) : les mesures attendent sur le disque, puis sont rangées à leur vraie date.
Après un redémarrage de la machine, celles qui restaient ne peuvent plus être datées : une fois l'heure sûre,
elles sont rangées sous `heure-inconnue-….rtcm3`, sans fichier RINEX. C'est aussi le cas quand un disque plein a
empêché de les ranger : libérer de la place avant de redémarrer la machine. L'attente prend au plus
512 Mio par sortie RINEX, tous démarrages compris : au-delà, les fichiers des démarrages précédents sont effacés,
le plus ancien d'abord, puis les mesures suivantes ne sont plus gardées.

**Station sans serveur de temps** (isolée, sans Internet) : une horloge juste ne suffit pas, même gardée par une
pile ou réglée à la main, car rien ne le prouve à la Station. Sans éphémérides du récepteur, aucun fichier RINEX
n'est publié et la sortie passe en erreur au bout de 5 minutes. Il faut donc l'un des deux :

- un serveur de temps, même sur le réseau local, qui synchronise le système ;
- les éphémérides du récepteur (messages 1019, 1042, 1045 ou 1046), avec une horloge juste à quelques heures près.
  Quatre satellites suffisent, en quelques minutes d'ordinaire. Au changement de semaine GPS (nuit de samedi à
  dimanche, vers 0 h UTC), les éphémérides ne disent pas la semaine avec certitude : un démarrage à ce moment peut
  attendre jusqu'à 6 heures environ, avec la sortie en erreur, puis tout est publié à la bonne date.

## 4. Mettre à jour, désinstaller

- Mise à jour : relancer `sudo bash install.sh` (avec `--version X.Y.Z-rc.N` tant qu'il n'y a pas
  de version définitive), **sans `--replace-rtkbase`** même si la station a
  remplacé RTKBase ; la configuration et le retour à RTKBase sont gardés. Redonner les options
  propres à la machine (`--sans-pare-feu`, `--from-source`…).
- Désinstallation : `sudo bash install.sh --uninstall` (configuration gardée),
  `--uninstall --purge` (tout effacé, après confirmation).

## 5. Publication des binaires (mainteneurs)

La marche à suivre est dans [`docs/publication.md`](../publication.md). En bref : une étiquette
`vX.Y.Z` (ou `vX.Y.Z-rc.N` pour une version candidate) lance le flux
`.github/workflows/publication.yml`, qui construit la Station C
(`c_port/station-paquet/construire.sh`) en programmes statiques (musl) pour `aarch64`, `armv7`
(Raspberry Pi 2 et suivants en système 32 bits ; pas les Pi 1, Zero et Zero W, en `armv6l`) et `x86_64`, contrôle qu'ils sont statiques et qu'ils démarrent, puis
signe `SHA256SUMS` avec la clé de publication, vérifie cette signature, et prépare une version
GitHub **en brouillon** avec les archives `rtkc-station-c-<version>-<cible>.tar.gz`,
`SHA256SUMS` et `SHA256SUMS.sig`. Une personne la publie ensuite à la main. Sans clé de
publication dans le dépôt, ou si l'environnement GitHub qui garde la clé privée n'est pas
protégé, le flux ne crée aucune version.

Le script d'installation en ligne télécharge sous ce même nom d'étiquette. Sans `--version`, il
prend la dernière version définitive publiée ; une version candidate se demande par
`--version X.Y.Z-rc.N`. Sans `--version`, il ne remplace pas un programme installé par une
version plus ancienne. Ce téléchargement n'a pas encore été essayé contre une vraie version
publiée : en cas d'échec, installer depuis le paquet téléchargé (`--binary`) ou par
`--from-source`.

## 6. Notes de migration d'une installation particulière

Les notes qui suivent la migration d'une installation particulière décrivent un réseau, pas le
logiciel : elles restent dans le dépôt du hub, dossier `docs/station/`.
