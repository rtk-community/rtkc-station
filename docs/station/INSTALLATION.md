# Installer Station de RTK Community (et remplacer RTKBase)

Pour toute machine Linux avec systemd : Raspberry Pi (64 ou 32 bits ; pas de paquet pour les Pi 1,
Zero et Zero W, en `armv6l`), PC, serveur, Debian, Ubuntu, Raspberry Pi OS, Armbian, Fedora. Sans systemd (routeur, NAS) : l'image Docker,
`deploy/station/conteneur/`.

## 1. Installation neuve

**Stockage conseillé.** La Station fonctionne sur carte SD. Les enregistrements jour et nuit et
les calculs de position écrivent souvent sur le disque. Pour limiter l’usure de la carte, préférez
un **SSD sur le port USB 3 bleu** ou un **NVMe** si la machine le permet. Installez si possible
le système et les enregistrements sur ce disque. Sinon, gardez le système sur la carte et placez
les enregistrements et les fichiers de calcul sur le disque. Utilisez l’alimentation officielle du
Raspberry Pi. Gardez une sauvegarde des réglages sur un autre support.

```sh
curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/v1.0.0-rc.2/deploy/station/install.sh
```

```sh
less install.sh            # le lire avant de le lancer
```

```sh
sudo bash install.sh --version 1.0.0-rc.2
```

Il n'y a pas encore de version définitive : sans `--version`, le script ne trouve rien. La
commande donne donc le numéro de la version candidate publiée. Il est aussi dans l'adresse du script :
chaque version s'installe avec le sien.

Ouvrez `http://<adresse de la machine>:8080` sur le même réseau, avec l'adresse IP
ou un nom en `.local`. Avec la **1.0.0-rc.2** installée ci-dessus, l'assistant demande
un code affiché à la fin de l'installation et dans `sudo journalctl -u rtkc-station`.
Cette version ne propose pas encore la reprise d'un fichier depuis la page.

### Premier démarrage de la version de développement

L'Accueil et tous les menus sont disponibles même sans récepteur. « J'ai déjà un fichier
de réglages » ouvre un aperçu d'un fichier de Station ou d'un `settings.conf` de RTKBase
([guide](../guides/sauvegarde-station.md)). Si un récepteur arrive entre l'aperçu et votre
accord, relisez l'aperçu avant de confirmer à nouveau.

Une Station neuve écoute chaque port à sa vitesse actuelle. Elle essaie les autres
vitesses uniquement si le port est muet et si elle peut vérifier qu’il est libre.
Elle ajoute le premier récepteur qui fournit les observations attendues et redémarre
pour enregistrer les mesures au format RINEX 3.04, un fichier par jour au pas de
30 secondes. Si vous connaissez déjà la position,
indiquez-la dans la page. Sinon,
suivez l'avancement sur l'Accueil. Quand le fichier de 24 h est prêt, téléchargez-le,
faites-le calculer par un service de calcul et collez le rapport dans la Station. Le
service en ligne de l'IGN était fermé le 28 décembre 2026 ; l'Accueil mène au site
<https://rgp.ign.fr/>, qui indique s'il est ouvert. Si la Station est reliée à un hub
qui le permet, l'Accueil propose d'abord de lui demander une moyenne de 24 h. L'opérateur
du hub doit l'accepter, puis vous communiquer la position à saisir. La Station ne calcule
pas elle-même une position précise. Vérifiez la position avant de configurer les sorties. La Station n'envoie aucune correction tant que vous
n'avez pas configuré de diffusion.

**Position approximative.** Sans position déclarée, la Station peut relayer la position
calculée par le récepteur dans un message RTCM 1005 ou 1006. Les rovers peuvent alors
être décalés de plusieurs mètres, même avec une solution annoncée comme centimétrique.
Cette position peut aussi changer après une coupure de courant. L’avertissement de
l’Accueil et du formulaire d’ajout du caster laisse l’envoi actif. Si le récepteur ne
fournit aucun de ces messages et qu’aucune position n’est déclarée, les rovers ne
peuvent pas utiliser les corrections. Ouvrez **Réglages › Récepteur › Position**,
saisissez les coordonnées ou collez le rapport, vérifiez les valeurs puis confirmez.

Pour un récepteur supplémentaire ou une entrée TCP, ouvrez **Réglages › Station**.
La limite est de quatre récepteurs branchés. Chacun compte, même en secours dans une
chaîne qui en a déjà un. Une entrée NTRIP ou la reprise d'une autre chaîne ne compte pas.
Cette page remplace l'ancienne commande `--add-receiver`. Si le conteneur conserve
`STATION_ADD_RECEIVER=1`, la Station le signale dans le journal et démarre normalement.

Deux adaptateurs identiques dépourvus de numéro de série peuvent partager le même nom
stable. Vérifiez le port et le récepteur concernés. L'ouverture du port peut faire varier
les signaux DTR et RTS sur certains matériels.

### Régler le récepteur depuis l’Accueil

La Station écoute le récepteur sans lui envoyer de commande. S’il fournit déjà
des mesures, elle conserve ses réglages. Sinon, vérifiez d’abord si le récepteur
utilise une position fixe. Le réglage automatique peut la remplacer, notamment sur
les UM980, UM982 et mosaic. Pour la conserver, utilisez **Système › Entretien**.
Si vous souhaitez remplacer les réglages, cliquez sur **Régler le récepteur**.
La page demande alors le mot de passe, ou propose de le choisir s’il n’existe pas encore.
Gardez l’Accueil ouvert. Si la Station redémarre pour ajouter le récepteur,
le réglage reprend sur cette page sans second clic.

Après votre clic, la Station écoute chaque vitesse sans rien envoyer. Si elle
reçoit des mesures, elle enregistre la vitesse trouvée et conserve les réglages
du récepteur. Sinon, elle l’interroge pour identifier son modèle. Elle ne modifie
jamais la vitesse du récepteur. Si le port reste ambigu, précisez-le. Pour un u-blox sur UART à
moins de 115 200 bauds, branchez le récepteur directement en USB. Un mosaic
peut demander ses identifiants. Sur UM980, UM982 et mosaic, la Station
interrompt le réglage si elle détecte une position fixe ou si elle ne peut
pas confirmer le mode du récepteur.

Le profil conseillé active les mesures brutes à 1 Hz sur les u-blox F9P et X20P,
ou les messages RTCM MSM7 sur les UM980, UM982 et mosaic. Il ne fixe aucune
coordonnée. La Station attend les mesures pendant une minute au maximum avant
d’enregistrer le réglage dans le récepteur. Elle reprend la lecture à la fin
de l’opération, même si vous fermez la page.

Si les mesures arrivent plus tard ou après une interruption, l’Accueil peut
proposer **Enregistrer dans le récepteur**. La Station vérifie à nouveau
le modèle, l’identité du récepteur et les mesures. Sur u-blox, elle relit aussi
les réglages temporaires. Si elle ne peut pas les confirmer ou si le récepteur
a changé, elle retire la proposition et ne demande aucun enregistrement.
Un réglage confirmé dans **Entretien** retire aussi cette proposition.
Les réglages temporaires peuvent disparaître dès que le récepteur est éteint.

Après une restauration, si le port d’origine est absent, l’Accueil propose
d’adopter le récepteur de remplacement. S’il émet uniquement des phrases
NMEA, le réglage suit le changement de port après votre accord. Un récepteur
sur adaptateur série peut apparaître comme « Appareil branché, aucune donnée »
si le port n’est pas à sa vitesse. **Utiliser et régler ce récepteur** le met
à la place de l’ancien, puis cherche la vitesse.

Sur u-blox, **Revenir aux réglages d’avant** est disponible si la Station a pu
lire et sauvegarder toutes les valeurs concernées avant l’envoi. Les autres
modèles ne disposent pas de cette sauvegarde automatique.

En cas d’échec ou de modèle inconnu, suivez le lien vers **Système › Entretien**.
Si un récepteur cesse d’émettre, l’Accueil indique lequel et, si elle la connaît, l’heure de la dernière donnée.
Vérifiez d’abord son câble. Ce parcours a été essayé sur simulateur uniquement.

### Accès à la page

Utilisez un réseau local de confiance. Tant qu'aucun mot de passe n'est choisi, les appareils qui
s'y connectent directement lisent les pages et font les réglages courants. La clé et
l'envoi des mises à jour, l'entretien, le réglage et le firmware d'un récepteur, le téléchargement des
réglages avec les mots de passe, la restauration, la remise à zéro et la liaison à un hub
demandent toujours le mot de passe ; la page propose de le choisir la première fois. Dès qu'il
existe, tout changement le demande, même en local ; regarder reste libre.
La protection de lecture explicite (`[api] user`) reste active.
Dès qu'un mot de passe existe, un visiteur qui n'est ni connecté ni en accès local libre ne lit
que la page de connexion, `/health` et un état minimal (`/api/status`).
Si vous arrivez du sous-réseau d’un tunnel, la Station demande une connexion,
même si vous ouvrez son adresse locale.
Dans **Système › Machine**, choisissez un mot de passe : il permet de se connecter à distance et
devient nécessaire pour tout changement, même en local. Regarder les pages reste libre.
Si la Station contient déjà des mots de passe enregistrés (caster, hub, alertes…), la page demande
d'en retaper un, au choix, avant de choisir le premier ; la commande de la machine, plus bas, reste
toujours possible.
Vous pouvez ensuite cocher « Demander un mot de passe aussi sur le réseau local ».
Une Station en 1.0.0-rc.1 ou 1.0.0-rc.2 dont le mot de passe avait été choisi le demande encore
après la mise à jour : la case est déjà cochée. Décochez-la si vous préférez l'accès local libre ;
votre choix reste aux mises à jour suivantes. Sans mot de passe choisi, l'accès local devient libre,
comme sur une Station neuve : choisissez-en un dans **Système › Machine**, puis cochez la case si
vous voulez qu'il soit aussi demandé en local.
Les identifiants SSH restent ceux de la machine.

La page utilise HTTP. Gardez les sauvegardes contenant des mots de passe sur un réseau
de confiance. L'accès libre est réservé aux appareils du même réseau que la Station, vus
directement. Une fois le mot de passe choisi, la machine elle-même et le routeur doivent se
connecter, car un relais peut prendre leur adresse. En IPv6, le routeur n'est reconnu qu'à
l'adresse que donnent les routes de la machine, le plus souvent `fe80::…`. Depuis un autre réseau ou en conteneur,
la connexion est toujours nécessaire pour changer un réglage. Le premier mot de passe se
choisit alors sur la machine : `sudo rtkc-station --reset-password`, ou dans le conteneur
`docker exec -it <conteneur> rtkc-station --reset-password`, puis `docker restart <conteneur>`.

Pour traiter un autre de vos réseaux comme le réseau local, déclarez-le dans l'environnement
du service : `STATION_LOCAL_NETWORKS=192.168.2.0/24` (plusieurs réseaux privés séparés par des
virgules). La Station ne reconnaît pas un relais muet placé sur un autre appareil du même
réseau : cochez alors « Demander un mot de passe aussi sur le réseau local ».

### Docker et retour à une ancienne version

En conteneur, la Station écoute le port série partagé sous `/dev/ttyGNSS`. Le montage
ne permet pas le branchement à chaud. Après changement du périphérique, vérifiez le
nom stable et recréez le conteneur. Pour revenir à une version qui refuse une Station
sans récepteur, arrêtez le conteneur et conservez une copie des réglages. Si
`config/station.toml` ne contient aucune chaîne et que l'ancien programme le refuse
avec `--check`, renommez-le en `config/station.toml.neuve` avant de démarrer
l'ancienne image. Gardez toute copie existante. Avec le script d'installation
native, cette mise de côté se fait automatiquement.

**Réglage manuel dans Système › Entretien**. Un ZED-F9P sorti de sa boîte peut n'émettre que du NMEA.
Ajoutez-le dans Réglages › Station et ouvrez sa maintenance. Choisissez le
modèle (u-blox F9P/X20P en données brutes, conseillé : la station convertit elle-même ; ou RTCM 3 natif pour u-blox, UM980/UM982, mosaic) et le port du récepteur où arrive le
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
pose aussi le pare-feu de la machine. Son outil est livré dans le paquet signé et n'est jamais
téléchargé à part : avec `--binary`, l'installation se fait donc sans Internet, en gardant
`rtkc-pare-feu` à côté du script, qui vérifie son empreinte SHA-256. `nftables` et
`python3` doivent déjà être sur la machine : sans `nftables`, la Station s'installe, mais le script prévient que le pare-feu n'est pas posé. Un outil absent ou différent
arrête l'installation avant qu'elle ne touche au système. La 1.0.0-rc.2 télécharge encore cet outil et
vérifie son empreinte.
Il crée le compte système `rtkc` (groupe `dialout`, rien d'autre), les dossiers
`/etc/rtkc-station` (configuration, mots de passe en `secrets/`, mode 0600) et
`/var/lib/rtkc-station`, et le service `rtkc-station` durci (système de fichiers en
lecture seule hors de ces deux dossiers, aucun privilège).

| Option | Effet |
| --- | --- |
| `--edition station\|master` | Ancienne option acceptée pour les scripts existants. La Station unique gère jusqu'à quatre récepteurs, les entrées de secours, le serveur TCP et les fichiers RTCM. |
| `--version X.Y.Z` | une version précise, candidate comprise (`X.Y.Z-rc.N`) ; défaut : la dernière version définitive |
| `--verifier <archive>` | ne fait que vérifier un paquet publié déjà téléchargé (signature, puis empreinte) ; rien n'est installé, `sudo` inutile |
| `--binary <fichier>` | hors ligne : binaire copié sur la machine. Seule dérogation à la signature : le script ne vérifie alors ni signature ni empreinte ; à réserver à un programme extrait d’un paquet signé déjà vérifié |
| `--from-source` | réservé au développement, hors du parcours d’installation signé. Construction sur place de la Station C (gcc 14 ou clang 18, make, libevent, OpenSSL, zlib, proposés par apt s'ils manquent ; gcc 14 n'existe qu'à partir de Debian 13 ou Ubuntu 24.04 ; quelques minutes sur un Pi) |
| `--listen 0.0.0.0:8080` | adresse IP et port (1 à 65535) de l'interface ; avec `--replace-rtkbase`, écrits dans la configuration reprise (`[api] listen`) |
| `--yes` | sans question (déploiement en série) |

Ressources : 20 Mo de mémoire pour relayer un récepteur multiconstellation vers trois casters ;
un Raspberry Pi de 1 Go suffit.

### Vérifier le site avant de partir

Sur l’accueil de Vigie, lancez **Bilan avant de quitter le site**. Laissez la page ouverte
deux minutes avec un mobile local connecté. Les lectures habituelles de Vigie suffisent.
Le bilan ne relance aucune liaison et ne change aucun réglage. Vous pouvez exporter un
relevé JSON daté pendant ou après la mesure. L’export utilise les numéros des chaînes
et des sorties dans l’ordre affiché. Il exclut leurs noms, les adresses et les coordonnées.

- **Observé localement** indique de nouvelles observations GNSS. Sur une sortie RTCM,
  les octets doivent progresser et la Station doit avoir écrit des observations récentes.
  La position 1005 ou 1006 en entrée est distincte de celle transmise sur chaque sortie NTRIP.
- **Confirmé à distance** indique que le Hub associé à la chaîne a répondu avec une source
  connectée, des époques et une trame récente. Le délai maximal est de 30 secondes.
  Après une coupure, la même trame ne suffit plus. L’âge de la dernière trame connue reste visible.
- **Non vérifié** indique que le dernier relevé ne suffit pas. Regardez aussi le nombre de
  relevés positifs depuis le début. Un fichier RINEX qui attend sa prochaine écriture peut
  rester non vérifié. Contrôlez les fichiers clos dans **Enregistrements**.

La réception du mobile et la précision de la position restent à vérifier sur place.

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

**Seul le premier récepteur peut être ajouté automatiquement sur une Station neuve.**
Vous disposez dès le départ de quatre emplacements, de l'enregistrement horaire,
de l'entrée de secours et du contrôle croisé. Choisissez le rôle de chaque récepteur
supplémentaire dans Réglages. Une ancienne Station Master ou simple garde ses réglages.
Une ancienne clé `mode` de `station.toml` est acceptée et ignorée.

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

### Arrêter ou reprendre l'enregistrement

L'interrupteur **Enregistrer les mesures** se trouve dans **Réglages → Récepteur → Enregistrement** et en haut de la
page **Enregistrements**. Il y en a un par enregistrement : arrêter le RINEX n'arrête pas le RTCM brut. Ni l'arrêt ni la
reprise ne coupent la diffusion des corrections, et la Station ne redémarre pas.

- **Arrêt** : le fichier en cours est fermé, complet jusqu'à l'arrêt, et envoyé au dépôt s'il y en a un. Aucun fichier
  n'est effacé pendant l'arrêt, même plus vieux que les jours gardés. Les envois en échec attendent la reprise ou le
  prochain démarrage. Format, jours gardés et dépôt restent réglés, et le choix tient après un redémarrage.
  Le fichier est d'abord fermé sur place : un dépôt qui ne répond plus ne le retient pas, son envoi suit. Tant que le
  fichier n'est pas fermé, la page indique « Arrêt en cours ». Si l'heure de la Station n'est pas encore sûre, les
  dernières mesures attendent, puis sont datées et publiées dès qu'elle l'est. Laisser la machine allumée jusque-là :
  après un redémarrage de la machine, ces mesures sont gardées, mais ne peuvent plus être datées. Si la place manque,
  les dernières mesures sont gardées, la page le dit, et le fichier est publié dès que la place revient.
- **Reprise** : l'heure ou le jour déjà commencé se poursuit dans un nouveau fichier RINEX (`-2`). Pour le RTCM brut, la
  suite de l'heure s'ajoute au même fichier. La règle des jours gardés s'applique de nouveau : les fichiers trop vieux
  sont supprimés, et la page dit avant combien de jours sont concernés.

Si `station.toml` a été modifié à la main sans redémarrer la Station, l'arrêt ou la reprise la redémarre pour tout
appliquer ; la page le dit alors. Dans ce fichier, un enregistrement arrêté porte `enabled = false`.

### Fichiers enregistrés

Un fichier RINEX publié n'est jamais remplacé par un autre enregistrement. Une même heure (ou un même
jour) peut donc avoir plusieurs fichiers : `…_01H_…` puis `…_01H-2_…`, `…_01H-3_…`. Une nouvelle partie
commence quand le numéro de station du flux change, quand l'antenne déclarée change (type, numéro de
série, hauteur), quand une base voisine prend le relais ou le rend, ou quand la Station reprend une heure
déjà publiée (redémarrage, reprise après un arrêt). Pendant un secours par une base voisine, le fichier porte l'antenne et la position de cette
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

**Prévoir la place avant de quitter le chantier.** Dans **Enregistrements › Capacité jusqu’à la fin du chantier**,
choisissez la date de fin puis **Calculer**. La date correspond à minuit UTC au début du jour choisi. Pour enregistrer
jusqu’au soir du 4 janvier, choisissez le 5 janvier. À partir du 1er janvier à midi, la prévision compte quatre jours.
Le calcul fonctionne sans connexion au Hub et prend toutes les chaînes en compte, même dans l’onglet d’un seul récepteur.

- Les dossiers du même système de fichiers partagent la même place. Le numéro du volume vaut pour ce relevé.
  Les partitions qui ont chacune leur espace libre font l’objet de calculs séparés.
- Vigie soustrait une fois la réserve du volume et la place déjà engagée pour terminer les fichiers RINEX.
  Elle additionne ensuite les écritures prévues de chaque sortie active. Le rythme de chaque sortie est la
  moyenne de ses journées enregistrées parmi les sept derniers jours UTC terminés. Les interruptions pendant
  ces journées peuvent réduire la moyenne. Les journaux locaux de Vigie comptent sur le volume système
  d’après les octets datés de la même période, limitée à l’historique disponible.
- Chacun des cinq journaux est créé au premier événement de sa catégorie. Si certains manquent, Vigie
  indique combien ont été lus et additionne uniquement leurs écritures. Un journal effacé ne se distingue
  pas d’un journal jamais créé. La prévision risque donc de sous-estimer les écritures dans ce cas.
  Sans aucun événement antérieur au jour en cours, ou si un journal existant est illisible, la marge
  du volume des journaux reste inconnue.
- Avec 9 Go après réserve et 2 Go de RTCM plus 1 Go de RINEX par jour, il manque 3 Go pour quatre jours,
  avant d’ajouter les journaux. Les fichiers sans confirmation du dépôt occupent déjà de la place.
  La quantité sans confirmation porte sur les sept jours terminés et le jour en cours. Les fichiers plus anciens
  restent compris dans l’espace occupé. Le calcul ne promet aucun gain après un transfert ou une purge.
- Si un volume ou sa réserve restent inconnus, vérifiez les montages et relancez le calcul. Un historique
  insuffisant empêche de donner une marge pour le volume concerné. Si le journal d’envoi est incomplet, la
  quantité en attente reste inconnue. Le calcul ne modifie aucun réglage et ne supprime aucun fichier.

La prévision est datée. Recalculez-la après un changement de support ou de réglage. Elle ne tient pas compte des
futures écritures des autres logiciels. L’option `GET /api/records?campaign=1` limite le relevé des fichiers aux
huit dates utiles et ajoute les mesures des volumes et les totaux des journaux. La lecture ordinaire de
`/api/records` reste inchangée. Si les limites de lecture de la Station sont atteintes même sur cette période,
Vigie signale la liste incomplète et ne donne pas de prévision.

**Carte presque pleine.** Les jours plus vieux que la durée de conservation sont effacés chaque jour. Si le disque
des enregistrements se remplit quand même, **Système › Disques et données › Quand la carte est presque pleine**
donne deux choix :

- **Mettre en pause** (choix d'origine, sur une Station neuve ou mise à jour) : aucun jour n'est
  effacé pour faire de la place. Les enregistrements se mettent en pause quand la **réserve** est atteinte : 5 % du disque
  du système, 1 Go au moins, 2 Go au plus (1 Go sur une carte de 16 Go, 1,6 Go sur 32 Go, 2 Go sur 64 Go). Cette place
  reste au système, à la diffusion, aux réglages, aux journaux et aux mises à jour. Les enregistrements reprennent seuls
  quand la place revient (un quart de plus que la réserve) ; le temps de la pause manque dans les fichiers. Un fichier
  RINEX qui ne tient pas est remis à plus tard : ses mesures restent dans leur tampon, et il se fait seul ensuite. Sur un
  disque réservé aux enregistrements, la réserve est de 5 %, 512 Mo au plus.
- **Effacer les plus anciens** : quand le disque est rempli à 95 %, **ou dès qu'il reste moins d'une fois et demie la
  réserve** (1,5 Go sur une carte de 8 ou 16 Go, 2,4 Go sur 32 Go, 3 Go à partir de 64 Go), les jours les plus anciens
  sont effacés, même plus récents que la durée de conservation, jusqu'à repasser dessous. Sur 16 Go, cela commence donc
  vers 91 %. La page donne le chiffre de votre disque, montre d'abord ce qui sera perdu (jours et taille) et demande une confirmation.

La page montre aussi la place libre, le débit mesuré par jour et le nombre de jours que ce disque peut garder. Elle le dit
quand la durée de conservation réglée ne tient pas : par exemple, 675 Mo par jour pendant 30 jours font 20 Go. Un
avertissement part quand il reste 7 jours, un second à 2 jours, puis une alerte critique à la pause. Sans jour complet
d'enregistrement, aucun nombre n'est donné.

Un disque des enregistrements peut aussi se bloquer sans rendre d'erreur : il ne répond plus du tout. La diffusion, la page
et les enregistrements des autres disques continuent. La page le dit après une dizaine de secondes, et une alerte part. Pendant ce
temps, les mesures attendent en mémoire, 8 Mo au plus par enregistrement : un quart d'heure à plus d'une heure selon le débit.
Au retour du disque, elles sont écrites dans l'ordre. Au-delà, les plus récentes sont perdues ; le journal donne leur nombre.
La liste et le téléchargement des fichiers répondent que ce disque ne répond plus. Une suppression déjà demandée peut encore
se faire à son retour.

Limites connues :

- cela vaut pour un disque réservé aux enregistrements. Si c'est le disque du système qui se bloque, les réglages et les
  journaux de la Station attendent avec lui ;
- une sauvegarde chiffrée rangée sur un disque qui ne répond plus (`dir` de `[backup]`) attend son retour, sans gêner la
  diffusion ni la page. L'état des sauvegardes le dit au bout d'une minute ;
- quand la Station s'arrête pendant le blocage, les mesures encore en mémoire sont perdues. Celles déjà écrites sont
  publiées au démarrage suivant ;
- selon la panne, Linux lui-même peut empêcher un programme bloqué de se terminer. L'arrêt ou le redémarrage du service
  attend alors le disque, ou un redémarrage de l'appareil. Les essais bloquent les accès au disque dans le programme ; un
  disque gelé dans le noyau n'a pas été essayé.

Les sauvegardes chiffrées respectent aussi la réserve : une archive qui l'entamerait n'est pas écrite, et l'état des
sauvegardes le dit. Le contrôle de la place avant une mise à jour du système, et le nouveau programme de lancement, sont
posés par `install.sh` : relancez-le une fois (`sudo bash install.sh`). Une mise à jour depuis la page ne remplace que le
programme.

La diffusion continue dans tous les autres cas, et la Station redémarre normalement même avec un disque plein. Sans ce second
choix, un seul effacement automatique existe en plus de la durée de conservation : les mesures d'un ancien démarrage
impossibles à dater, au-delà de 512 Mio (voir ci-dessus).

Avec « Effacer les plus anciens » :

- Tous les enregistrements en marche du même disque comptent ensemble. Un enregistrement arrêté ou suspendu garde tous
  ses jours. Les jours jamais envoyés au dépôt partent en dernier, et le journal les nomme. La journée en cours et la veille restent toujours, ainsi qu'un jour en cours
  d'envoi ou de reprise.
- L'effacement commence au plus tôt 24 heures de marche après ce choix et après l'avertissement (5 points avant le
  seuil) : copiez avant ce que vous voulez garder.
- Seuls les fichiers écrits par la Station s'effacent. Un jour où vous avez rangé un autre fichier, un sous-dossier ou
  un lien reste entier, et la page le compte à part. Un enregistrement dont vous avez changé le nom de station
  (`marker`) garde aussi ses anciens jours RINEX.
- Si la place est prise surtout par d'autres fichiers ou par des enregistrements arrêtés, effacer les anciens jours ne suffirait pas : ils sont gardés,
  et la page vous demande de libérer de la place. Quand la réserve est proche, seul le strict nécessaire est effacé pour
  s'en éloigner, si cela suffit.
- Un passage n'efface jamais plus de jours que leur taille ne le demande. Si la place ne revient pas (disque à instantanés,
  disque réseau, fichier encore ouvert), la Station attend une heure, essaie un seul jour, puis n'efface plus rien jusqu'à un
  nouveau choix ou un redémarrage : la page le dit, et la pause protège la réserve.
- Deux enregistrements dans le même dossier comptent une fois. Si l'un est arrêté, rien n'y est effacé. Rien non plus
  dans un dossier qui est un lien : la page le dit.
- Le seuil se règle au même endroit, de 50 à 95 %.
- Chaque enregistrement a ses propres 24 heures. S'il est suspendu puis repris, ou ajouté avec d'anciens jours, ses jours
  sont annoncés tout de suite, mais rien n'y est effacé avant 24 heures ; d'ici là, seuls les autres donnent de la place.
- Les 24 heures d'avertissement valent pour un choix, un seuil et un disque. Elles repartent du début si l'un des trois
  change, même après la reprise d'un fichier de réglages (l'aperçu dit alors que ce fichier active l'effacement, et à
  quel seuil), si le disque a été débranché, si la Station est restée arrêtée plus d'un jour ou si l'heure a sauté.

**Disque externe.** Quand les enregistrements sont réglés sur un autre disque que celui du système (clé, disque USB, NAS) et
que ce disque est absent ou pas monté, rien n'est écrit à sa place sur la carte : les enregistrements se mettent en pause,
la page et les alertes nomment le dossier, et la diffusion continue. Ils reprennent seuls au retour du disque. Un autre
disque externe monté au même endroit s'utilise sans question. Pour enregistrer désormais sur la carte :
**Système › Disques et données › Enregistrer sur le disque du système** (le dossier de la carte doit appartenir au compte
`rtkc`). La Station retient le disque de chaque dossier dans
`enregistrements-disques.json`. Elle regarde aussi les montages prévus dans `/etc/fstab` : celui qui n'est pas fait met les
enregistrements en pause, même si la carte servait avant, sauf si vous avez choisi la carte par ce bouton. Ce choix s'oublie
au retour du disque.

Pour installer un tel disque, le plus simple est de le monter sur `/var/lib/rtkc-station/enregistrements`, avant de
remplir ce dossier. Le service n'a le droit d'écrire que sous `/etc/rtkc-station` et `/var/lib/rtkc-station`.

```bash
sudo mkdir -p /var/lib/rtkc-station/enregistrements
```

```bash
echo 'UUID=<identifiant du disque> /var/lib/rtkc-station/enregistrements ext4 defaults,nofail 0 2' | sudo tee -a /etc/fstab
```

```bash
sudo mount /var/lib/rtkc-station/enregistrements
```

```bash
sudo chown rtkc:rtkc /var/lib/rtkc-station/enregistrements
```

```bash
sudo systemctl restart rtkc-station
```

Si le disque est déjà monté ailleurs, par exemple sur `/mnt/ssd`, un montage lié convient aussi, dans `/etc/fstab` :
`/mnt/ssd/enregistrements /var/lib/rtkc-station/enregistrements none bind,nofail,x-systemd.before=rtkc-station.service 0 0`.

Les choix pour une carte presque pleine sont dans `vigie-ajouts.json`. La version 1.0.0-rc.2 ne lit pas ce fichier : après un retour en arrière,
elle n'efface que les jours plus vieux que la durée de conservation, et les réglages reviennent à la mise à jour
suivante.

Tant que l'heure n'est pas sûre, la durée de conservation n'efface aucun fichier RTCM brut ; elle s'applique dès que l'heure
le devient.

**Station sans serveur de temps** (isolée, sans Internet) : une horloge juste ne suffit pas, même gardée par une
pile ou réglée à la main, car rien ne le prouve à la Station. Sans éphémérides du récepteur, aucun fichier RINEX
n'est publié et la sortie passe en erreur au bout de 5 minutes. Il faut donc l'un des deux :

- un serveur de temps, même sur le réseau local, qui synchronise le système ;
- les éphémérides du récepteur (messages 1019, 1042, 1045 ou 1046), avec une horloge juste à quelques heures près.
  Quatre satellites suffisent, en quelques minutes d'ordinaire. Au changement de semaine GPS (nuit de samedi à
  dimanche, vers 0 h UTC), les éphémérides ne disent pas la semaine avec certitude : un démarrage à ce moment peut
  attendre jusqu'à 6 heures environ, avec la sortie en erreur, puis tout est publié à la bonne date.

## 4. Si les réglages sont refusés

Après une minute de marche, la Station garde une copie de `station.toml`, sa dernière configuration bonne. Si
le fichier est ensuite refusé, absent ou illisible, elle démarre avec cette copie et continue de diffuser.
Un encadré en tête de chaque page donne la raison, avec le numéro de la ligne quand il est connu, et propose
les copies encore valables :

- **Remettre** remplace le fichier refusé par la copie choisie et redémarre la Station. Le fichier refusé est
  gardé à côté, sous le nom `station.toml.refusee-<date>` ;
- vous pouvez aussi corriger le fichier sur la machine. La Station le relit toutes les 30 secondes et
  redémarre dès qu'il est accepté.

Les réglages ne se modifient pas dans la page tant que le fichier n'est pas réparé. Une alerte part par les
canaux choisis ; sans copie utilisable, par ceux du fichier refusé quand ils peuvent être lus.

**Antenne déplacée** : si le fichier refusé donne une autre position, une autre antenne ou une autre hauteur que la
copie, à plus d'un centimètre près, le récepteur concerné passe en quarantaine. Aucune correction ne sort, ni vers les
casters, ni vers les sorties locales, ni vers un autre récepteur qui s'en sert. Ses enregistrements et les autres
récepteurs continuent. L'encadré montre les deux positions et une alerte critique part. La quarantaine tient après un
redémarrage. Elle se termine quand le fichier est corrigé et accepté, quand une copie est remise, ou quand vous
confirmez dans la page que l'antenne n'a pas bougé (« Garder l'ancienne position »). Si la position ne se lit pas dans le
fichier refusé, la diffusion continue avec une alerte critique.

Si le fichier refusé réserve la page à la machine ou lui met un mot de passe, la page en tient
compte tout de suite. Sans copie utilisable, rien n'est diffusé mais la page s'ouvre, avec l'adresse et le mot de
passe du fichier refusé. S'ils ne peuvent pas être lus (fichier absent, vide, coupé ou illisible, table `[api]` ou son
adresse absente, réglage ou fichier du mot de passe disparu), la page ne s'ouvre que sur la machine, à `http://127.0.0.1:8080`, et le journal le dit.
Depuis un autre ordinateur : `ssh -L 8080:127.0.0.1:8080 compte@station`, puis `http://127.0.0.1:8080`.

Si le port de la page est déjà pris, la page s'ouvre sur le premier port libre parmi les neuf suivants (par
exemple 8081) et revient à sa place dès que possible. Si l'adresse demandée n'existe pas sur la machine, la
page attend qu'elle revienne. La diffusion continue dans les deux cas. `sudo journalctl -u rtkc-station`
donne l'adresse et la raison.

Une seule Station tourne par fichier de réglages. Un deuxième programme lancé avec le même fichier s'arrête et
le dit, sans rien diffuser.

## 5. Mettre à jour, désinstaller

- Mise à jour : reprendre l'`install.sh` de la nouvelle version (§ 1) et le lancer (avec
  `--version X.Y.Z-rc.N` tant qu'il n'y a pas de version définitive), **sans `--replace-rtkbase`** même si la station a
  remplacé RTKBase ; la configuration et le retour à RTKBase sont gardés. Redonner les options
  propres à la machine (`--sans-pare-feu` par exemple).
- Le bouton de mise à jour de la page change seulement le programme, pas l'outil du pare-feu. Si votre
  Station a un pare-feu, lancez une fois l'`install.sh` ou le `mettre-a-jour.sh` de la nouvelle version.
- Désinstallation : `sudo bash install.sh --uninstall` (configuration gardée),
  `--uninstall --purge` (tout effacé, après confirmation).

## 6. Publication des binaires (mainteneurs)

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
version plus ancienne. En cas d’échec, arrêtez-vous et vérifiez le numéro de version.
Pour installer hors ligne, suivez la [vérification du paquet signé](../publication.md)
avant d’extraire le programme.

## 7. Notes de migration d'une installation particulière

Les notes qui suivent la migration d'une installation particulière décrivent un réseau, pas le
logiciel : elles restent dans le dépôt du hub, dossier `docs/station/`.

## Page Disponibilité : comptage des coupures

Le tableau « Coupures mesurées par récepteur » compte par jour UTC. Les interruptions entre deux
périodes de mesure d’un même jour sont comprises. Une coupure qui se prolonge après minuit UTC peut
compter sur les deux jours ; quand les deux parties sont gardées, la liste les réunit. La coupure en
cours n’est ajoutée qu’à sa fin. Les journaux écrits par une version ancienne peuvent compter moins
de coupures qu’il n’y en a eu.
