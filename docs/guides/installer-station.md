# Installer une Station sur Raspberry Pi

La **Station** est le logiciel de la base GNSS. Elle lit le récepteur, envoie ses corrections à un
ou plusieurs casters, et peut se relier à un hub. Elle tourne sur un Raspberry Pi (64 ou 32 bits),
et aussi sur toute machine Linux avec systemd.

## 1. Le matériel

- **Suffit** : Raspberry Pi Zero 2 W ou Pi 3B+, avec une carte microSD industrielle.
- **Recommandé** : Raspberry Pi 4 (2 Go) ou Pi 5 (4 Go), **câble réseau**, alimentation
  officielle.
- **Avec enregistrements** (RINEX, fichiers RTCM horaires) : un disque SSD en USB plutôt qu'une
  carte.
- La Station utilise environ 20 Mo de mémoire pour relayer un récepteur vers trois casters.

Le récepteur envoie du **RTCM 3**, ou ses données brutes telles que RTKBase les règle (UBX d'un
u-blox, SBF d'un Septentrio) : la Station les convertit elle-même.

Source : `docs/station/INSTALLATION.md` § 1, `docs/materiel/micro-ordinateurs.md` § 0,
`docs/manuel/fr/manuel.md` § 14 (Première mise en route).

## 2. Une seule Station

Il n'y a qu'**un programme**, `rtkc-station`, sans édition ni mode à choisir. Toutes ses fonctions
sont disponibles d'origine : jusqu'à 4 récepteurs, enregistrement horaire, entrée de secours,
contrôle croisé, tous les casters.

Une installation neuve commence avec **un récepteur**. Vous ajoutez les autres quand vous les
branchez, et vous choisissez vous-même le rôle de chacun. Pour une installation plus ancienne, voir
le guide [Une seule Station](fonction-station-simple-pro.md).

Source : `docs/station/INSTALLATION.md` § 3, `docs/exploitation/station-unique.md`.

## 3. Pas à pas (machine neuve)

1. **Préparez la carte.** Dans Raspberry Pi Imager : *Raspberry Pi OS Lite (64-bit)*, puis
   « Modifier les réglages » : nom d'hôte `rtkc`, un nom d'utilisateur et un mot de passe, le
   Wi-Fi s'il n'y a pas de câble, et dans l'onglet *Services*, « Activer SSH ». Écrivez la carte.

   **Armbian** convient aussi (essayé sur un Raspberry Pi 5) : écrivez une image Debian 13
   « Trixie » avec Armbian Imager. Si `curl`, `openssl` ou `python3` manquent, installez-les avant
   l'étape 4 : `sudo apt update && sudo apt install -y curl openssl python3`.

2. **Branchez** : la carte dans le Pi, le récepteur en USB, le câble réseau, puis
   l'alimentation. Attendez deux minutes.

3. **Connectez-vous** depuis votre ordinateur (Terminal sous macOS ou Linux, Terminal ou
   PowerShell sous Windows) :

   ```bash
   ssh utilisateur@rtkc.local
   ```

   Si le nom n'est pas trouvé, prenez l'adresse du Pi dans la liste des appareils de la box
   (par exemple `ssh utilisateur@192.0.2.42`). Le mot de passe ne s'affiche pas pendant la
   frappe : c'est normal.

4. **Téléchargez le script d'installation** (`deploy/station/install.sh` du dépôt), **lisez-le**,
   puis lancez-le :

   ```bash
   curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/v1.0.0-rc.2/deploy/station/install.sh
   less install.sh
   sudo bash install.sh --version 1.0.0-rc.2
   ```

   Le numéro est dans l'adresse du script et après `--version` : chaque version s'installe avec
   son script. Tant qu'il n'y a pas de version définitive, le script ne trouve rien sans lui
   (voir « Adresse de téléchargement », plus bas).

   Le script télécharge le paquet publié pour votre machine, dont il vérifie la signature et
   l'empreinte. L'outil du pare-feu est dans ce paquet (la 1.0.0-rc.2 le télécharge
   encore, puis vérifie son empreinte). Il crée un compte système `rtkc` sans
   privilège, les dossiers `/etc/rtkc-station` et `/var/lib/rtkc-station`, et le service `rtkc-station`.

5. **Répondez à la question** sur la liste des antennes de l'IGS (réponse par
   défaut : **non** ; voir [Antennes de l'IGS](fonction-antennes-igs.md)).

6. **Confirmez le pare-feu** : ouvrez une deuxième session SSH, puis répondez « o ». Sans réponse
   en 2 minutes, il est retiré tout seul. Si la connexion par nom est lente,
   essayez `ssh -4` avec le même compte et le même nom pour utiliser IPv4.

7. **Ouvrez la page** sur un appareil du même réseau de confiance, à `http://rtkc.local:8080`
   ou à l’adresse IP du Pi, port 8080. Si votre réseau donne des adresses IPv6 publiques,
   utilisez l’adresse IPv4.

   **Avec la 1.0.0-rc.2 installée à l’étape 4**, entrez le code donné par le script en fin
   d’installation. L’assistant de cette version vous guide pour le récepteur, la position et le
   caster. Utilisez l’adresse IP ou un nom en `.local`. La reprise d’un fichier depuis la page
   et les étapes ci-dessous concernent la version de développement.

8. **Version de développement.** L’Accueil et tous les menus s’ouvrent directement.
   Si vous avez un fichier de la Station ou un `settings.conf` de RTKBase, choisissez
   **J’ai déjà un fichier de réglages** puis vérifiez l’aperçu avant de restaurer
   ([guide](sauvegarde-station.md)). Pour une installation sans sauvegarde, branchez un
   récepteur libre. Dès que le premier récepteur série fournit des mesures, la Station
   l’ajoute, redémarre et prépare un fichier RINEX 3.04 par jour, avec une mesure toutes
   les 30 secondes (environ 5 à 10 Mo par jour). Pour ne pas enregistrer, décochez **Enregistrer
   les mesures** avant de choisir le récepteur, ou arrêtez l’enregistrement ensuite dans
   **Réglages → Enregistrement**. Pour une entrée TCP, utilisez **Ajouter à la main**.

   Sur l’Accueil, ouvrez **Je connais déjà la position** pour saisir vos coordonnées ou lire
   un rapport de calcul. Sinon, suivez l’enregistrement du premier fichier quotidien.
   Une fois complet, faites-le calculer par un service de calcul et collez son rapport. Si la
   Station est reliée à un hub qui le permet, vous pouvez d’abord lui demander une moyenne de
   24 h, avec l’accord de son opérateur.
   Vérifiez la position avant de choisir **Régler un caster**. Une position approximative
   transmise par le récepteur peut décaler les rovers de plusieurs mètres.

9. **Protégez la page avant tout accès extérieur.** Dans la version de développement, un
   appareil du réseau local fait les réglages courants tant qu’aucun mot de passe n’est choisi. Le mot de
   passe est demandé, ou choisi, au moment d’un geste protégé : mises à jour, réglage ou firmware d’un récepteur, sauvegarde
   avec les mots de passe, restauration, remise à zéro, liaison à un hub. Dans **Système › Machine › Mots de passe**, choisissez
   un mot de passe, puis cochez **Demander un mot de passe aussi sur le réseau local**.
   Une fois le mot de passe choisi, tout changement demande de se connecter ; regarder reste libre sur le
   réseau local si la case n’est pas cochée.

   Depuis un autre réseau, à travers un relais ou avec Docker, la connexion est nécessaire
   ([détails](../station/INSTALLATION.md#accès-à-la-page)). Utilisez un réseau de confiance pour la sauvegarde, car la page utilise HTTP. Gardez
   le port 8080 fermé sur Internet.

10. **Gardez vos réglages** : Système › Sauvegardes, « Télécharger mes réglages »
    ([guide](sauvegarde-station.md)).

**Récepteur neuf, version de développement.** Si le récepteur envoie seulement sa
position (NMEA), utilisez **Régler le récepteur** sur l’Accueil. La Station écoute sans
envoyer de commande avant votre clic. Au clic, la page demande le mot de passe, ou propose
de le choisir. Lisez d’abord l’avertissement si le récepteur est
déjà réglé sur une position fixe. Laissez la page ouverte et vérifiez le retour des
mesures.
[Voir les précautions par modèle](../station/INSTALLATION.md#régler-le-récepteur-depuis-laccueil).

### Autre récepteur en RTCM 3

Si l’Accueil indique que le modèle ne dispose pas de réglage automatique, dépliez
**Autre récepteur en RTCM 3**. La Station peut diffuser et enregistrer un flux RTCM 3
sans connaître le modèle. Si le récepteur émet déjà ce flux, vérifiez ses réglages
avant de les modifier.

1. Dans l’outil du fabricant, choisissez le mode base et la sortie RTCM 3 sur le port
   utilisé. En liaison série, réglez le même débit dans le récepteur et la Station.
   Par exemple, 115200 bauds conviennent si le débit des messages tient dans cette limite.
2. Faites émettre la position de référence (1005 ou 1006) et les observations MSM par
   constellation, par exemple 1074 ou 1077 pour le GPS. Une sortie NMEA seule ne donne
   pas ces mesures. Le message 1033 peut identifier le modèle mais reste facultatif.
3. Avant toute diffusion, comparez la position déclarée dans la Station à celle de la
   base. Les deux doivent décrire le même point de référence de l’antenne. Si les
   coordonnées divergent, vérifiez le repère et la hauteur d’antenne.
4. Dans **Liaisons**, contrôlez les messages reçus puis ceux transmis par chaque sortie.
   Si l’enregistrement RTCM est activé, vérifiez dans **Enregistrements** que le fichier
   se remplit.

La reconnaissance expérimentale du Quectel LG290P, lorsqu’elle est activée, peut
identifier le modèle par le port ou le message 1033. Elle ne configure pas le récepteur.

Source : `docs/manuel/fr/manuel.md` § 14 (Installer pas à pas, Première mise en route,
Système), `docs/station/INSTALLATION.md` § 1, `deploy/station/install.sh`.

**Adresse de téléchargement.** Les versions sont prises sur la page des publications fixée dans le
script (`RTKC_RELEASES_URL`) : <https://github.com/rtk-community/rtkc-station/releases>. La
version candidate à prendre est la 1.0.0-rc.2. Il n'y a pas encore de version définitive : sans
numéro, le script ne trouve rien ; il faut donner celui de la version candidate
(`--version 1.0.0-rc.2`). Deux autres voies restent possibles : `--from-source`
(construction de la Station C sur place : gcc 14 ou clang 18, donc Raspberry Pi OS fondé sur
Debian 13 ou plus récent ; quelques minutes) ou `--binary <fichier>`. Source :
`deploy/station/install.sh`, `INSTALL.md`, `docs/station/INSTALLATION.md` § 5.

## 4. Remplacer RTKBase sur le même Pi

**Vous venez de RTKBase ? Récupérez d'abord `settings.conf` : flasher efface la carte.** Avec une carte
neuve, donnez ce fichier à la Station au premier écran (« J'ai déjà un fichier de réglages »). Sans
changer de carte :

```bash
sudo bash install.sh --version 1.0.0-rc.2 --replace-rtkbase
```

1. Le script reprend la configuration de RTKBase (port du récepteur, position, antenne, casters
   en service).
2. Il la **vérifie avant** d'arrêter quoi que ce soit.
3. Après votre confirmation, il **arrête** RTKBase (sans le désinstaller).
4. Si la Station ne reçoit pas le récepteur dans les 60 secondes, **retour automatique** à
   RTKBase.

Gardez les droits de votre dossier personnel. Le script peut lire le fichier même dans
un dossier privé. Il en donne une copie temporaire au compte de la Station pour
l’import, puis la retire. Si plusieurs fichiers existent, choisissez le bon en
ajoutant `--settings "$HOME/rtkbase/settings.conf"` à la commande de reprise avec
un installateur dont l’aide mentionne cette option. Le chemin doit mener à un fichier
ordinaire de 4 Mio au plus, sans lien symbolique. Si vous avez des profils
Septentrio, laissez-les dans le dossier `receiver_cfg` à côté du fichier, avec
les mêmes limites. La copie de ces profils est aussi temporaire.

Pour rendre la main à RTKBase, utilisez la commande suivante avec le script de
l’installation. Elle a besoin du relevé de services créé lors du remplacement.

```bash
sudo bash install.sh --rollback
```

Le retour retire les règles propres à la Station. Vérifiez la protection des services
que vous remettez en route. Un pare-feu partagé avec un Hub est conservé.
Pour passer de nouveau à la Station, utilisez `--replace-rtkbase`. Cette option
est refusée si RTKBase est encore remplacé. Pour mettre la Station à jour, voir § 7.

La reprise a été essayée avec des réglages et des services simulés. La compatibilité
avec une installation complète de la dernière version de RTKBase reste à confirmer.

Source : `docs/station/INSTALLATION.md` § 2.

## 5. Relier la Station au hub

1. Dans la Station, ouvrez **Réglages › Appairage**, saisissez l’adresse du hub, choisissez les
   récepteurs, puis cliquez sur **Relier**.
2. Sur le hub, un administrateur ouvre **Bases › Appairages › Demandes** et clique sur **Accepter**.
3. La Station redémarre quelques secondes et affiche la liaison active.

Il n’y a ni code ni mot de passe à recopier. Vous pouvez fermer la page pendant l’attente.
Les cas particuliers sont décrits dans [Relier la Station à un hub](liaison-station.md).

Pour une Station éloignée du hub, le hub fournit aussi un tunnel chiffré WireGuard (fiche de la
base, « VPN »).

Source : `docs/manuel/fr/manuel.md` § 4 (appairage) et § 14 (Relier la station au hub),
`docs/exploitation.md` (Tunnel WireGuard).

## 6. Ce qui est ouvert sur le réseau

Le pare-feu de la Station n'ouvre, **depuis le réseau local seulement** : SSH, l'interface
(8080, aussi par le tunnel du hub), les sorties locales que vous avez configurées, le relais vers
la page du récepteur (8091, ouvert à la demande pendant 30 minutes) et SNMP s'il est réglé.

Source : `docs/manuel/fr/manuel.md` § 2 (Pare-feu), `deploy/pare-feu/rtkc-pare-feu`.

## 7. Mettre à jour, désinstaller

- Mise à jour : relancez `sudo bash install.sh --version <numéro>`, sans `--replace-rtkbase` ; la
  configuration est gardée. Le numéro n'est plus nécessaire quand une version définitive existe.
- Pour revenir à une **version précédente de la Station**, récupérez le script de cette
  version et lancez `sudo bash install.sh --version <ancienne>` en remplaçant
  `<ancienne>` par son numéro. Vérifiez la version minimale acceptée par le script.
  La commande `--rollback` est réservée à RTKBase.
- Pour désinstaller la Station en gardant la configuration, lancez
  `sudo bash install.sh --uninstall`. La désinstallation retire le pare-feu
  propre à la Station. Contrôlez les autres services exposés sur la machine.
  Ajoutez `--purge` pour effacer aussi la configuration et les données après
  confirmation. Le compte `rtkc` et les dossiers de retour éventuels
  `/var/lib/rtkc-station-reprise` et `/var/lib/rtkc-station-rtkbase` sont conservés.
- Mot de passe de la Station oublié : `sudo rtkc-station --reset-password`. La commande demande le
  nouveau mot de passe (réponse vide : elle en tire un et l'affiche une fois), l'enregistre sous le
  compte du service et relance la Station ; tous les appareils sont déconnectés. En conteneur :
  `docker exec -it <conteneur> rtkc-station --reset-password`, puis `docker restart <conteneur>`. Si le courriel des
  alertes est réglé, la page de connexion peut aussi envoyer un lien valable 30 minutes. Il porte
  l’adresse de la Station sur son réseau ; ailleurs, ajoutez la fin de l’adresse donnée dans le
  courriel à votre adresse habituelle.

Source : `docs/station/INSTALLATION.md` § 4, `docs/manuel/fr/manuel.md` § 12.

## 8. Ce qui est éteint par défaut

- **Liste des antennes de l'IGS** : aucun téléchargement sans votre « oui » (installation ou
  Réglages › Station).
- **Récepteurs supplémentaires** : un récepteur branché en plus est proposé dans Réglages, jamais
  ajouté tout seul.
- **Liaison au hub** : rien n'est envoyé à un hub avant l'appairage.
- **Mise à jour du firmware du récepteur par le hub** : rien ne se passe tant que
  `receiver_updates = true` et la clé de publication du hub ne sont pas écrits dans la section
  `[hub]` de `station.toml`.
- **Sauvegarde chiffrée** : seulement si vous remplissez la section `[backup]` de `station.toml`.
- **Relais vers la page du récepteur** : ouvert seulement à la demande, refermé au bout de
  30 minutes.
- **SNMP** : seulement s'il est réglé.
- **Protection du réseau local dans la version de développement**. L’option **Demander un mot de
  passe aussi sur le réseau local** se règle dans **Système › Machine**. Sans elle, un appareil du
  réseau local peut regarder ; tout changement demande le mot de passe dès qu’il est choisi.

Source : `deploy/station/install.sh`, `docs/exploitation/station-unique.md`,
`docs/exploitation.md` (Firmware des récepteurs), `docs/manuel/fr/manuel.md` § 14.

## 9. Ce que le dépôt ne précise pas, ou n'a pas essayé

- L'installation de cette version sur un vrai Raspberry Pi, avec de vrais récepteurs et un vrai
  hub, n'a pas été essayée.
- L'installation en ligne depuis GitHub sur un vrai Raspberry Pi non plus.

Source : `docs/exploitation/station-unique.md` § 6.
