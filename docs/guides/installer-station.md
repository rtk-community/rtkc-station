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

## 2. Un seul programme, deux modes

Le but du projet est **une seule Station** pour tout le monde :

- **mode simple** par défaut : un récepteur, les réglages essentiels ;
- **mode pro** : jusqu'à 4 récepteurs, enregistrement horaire, entrée de secours, contrôle
  croisé. Il s'allume dans les réglages, ou **tout seul** dès qu'un deuxième récepteur est
  déclaré. Écrire `mode = "simple"` dans `station.toml` garde la Station en mode simple.

**Où en est-on ?** Ce programme unique existe dans la nouvelle Station (écrite en C). Le script
d'installation `deploy/station/install.sh`, lui, installe encore le programme d'avant et **pose
encore la question de l'édition** : « 1 » Station (recommandée, touche Entrée) ou « 2 » Master.
Choisissez **1**. Le passage au programme unique se fait ensuite par son paquet (voir le guide
[Station : mode simple et mode pro](fonction-station-simple-pro.md)).

Source : `AGENTS.md` § 1, `docs/exploitation/station-unique.md` § 1 et § 4,
`deploy/station/install.sh` (en-tête), `CHANGELOG.md` (« Station C, une seule Station »).

## 3. Pas à pas (machine neuve)

1. **Préparez la carte.** Dans Raspberry Pi Imager : *Raspberry Pi OS Lite (64-bit)*, puis
   « Modifier les réglages » : nom d'hôte `rtkc`, un nom d'utilisateur et un mot de passe, le
   Wi-Fi s'il n'y a pas de câble, et dans l'onglet *Services*, « Activer SSH ». Écrivez la carte.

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
   less install.sh
   sudo bash install.sh --version 1.0.0-rc.1
   ```

   Le numéro est à donner tant qu'il n'y a pas de version définitive : sans lui, le script ne
   trouve rien (voir « Adresse de téléchargement », plus bas).

   Le script ne télécharge qu'un seul fichier : le programme publié pour votre machine, dont il
   vérifie l'empreinte. Il crée un compte système `rtkc` sans privilège, les dossiers
   `/etc/rtkc-station` et `/var/lib/rtkc-station`, et le service `rtkc-station`.

5. **Répondez aux questions** : l'édition (choisissez **1**), puis la liste des antennes de
   l'IGS (réponse par défaut : **non** ; voir [Antennes de l'IGS](fonction-antennes-igs.md)).

6. **Confirmez le pare-feu** : ouvrez une deuxième session SSH, puis répondez « o ». Sans réponse
   en 2 minutes, il est retiré tout seul.

7. **Terminez dans le navigateur** : ouvrez `http://rtkc.local:8080` (ou l'adresse du Pi,
   port 8080) depuis un appareil du même réseau. Le mot de passe d'une Station neuve est
   **`admin`**. Touchez ensuite « Commencer à neuf ». Vous avez déjà un fichier de réglages de la
   Station ou un `settings.conf` de RTKBase ? Touchez « J'ai déjà un fichier de réglages », vérifiez
   l'aperçu, et restaurez : l'étape 8 n'est plus à faire. L'assistant s'ouvre par l'adresse IP ou par
   un nom en `.local`, et non par un autre nom, comme `station.lan`. Si votre réseau donne des
   adresses IPv6 publiques, prenez l'adresse IPv4.

8. **Suivez les trois étapes de l'assistant** :
   1. brancher le récepteur (il est seulement écouté, aucune commande ne lui est envoyée) ;
   2. fixer la position (saisie, ou moyenne mesurée) ;
   3. se relier au caster (essai de connexion).

   La Station écrit sa configuration et redémarre en service.

9. **Changez le mot de passe de la page** : Système › Machine, carte « Mots de passe »
   (8 caractères au moins). Il est demandé pour tout changement. Tant que `admin` est en service,
   la page le rappelle, la base fonctionne normalement, et la connexion n'est possible que depuis
   le réseau local.

   Changez le mot de passe avant de rendre la page accessible par Internet. Téléchargez vos réglages
   depuis le réseau local : la page est en HTTP et le fichier contient des mots de passe.

   Deux cas échappent à la Station, qui y accepte `admin` : un relais ou un tunnel qui n'annonce
   rien dans ses en-têtes, et une box ou un Docker qui remplace l'adresse du visiteur par la sienne.

10. **Gardez vos réglages** : Système › Sauvegardes, « Télécharger mes réglages »
    ([guide](sauvegarde-station.md)).

**Récepteur neuf** (un u-blox F9P sorti de sa boîte, qui n'envoie que des positions NMEA) : après
« Écouter le récepteur », le volet **Configurer mon récepteur** le règle sans logiciel du
constructeur. Rien ne part sans la case « J'ai lu les commandes… ». Sans « Graver », couper
l'alimentation du récepteur annule l'essai.

Source : `docs/manuel/fr/manuel.md` § 14 (Installer pas à pas, Première mise en route,
Système), `docs/station/INSTALLATION.md` § 1, `deploy/station/install.sh`.

**Adresse de téléchargement.** Les versions sont prises sur la page des publications fixée dans le
script (`RTKC_RELEASES_URL`) : <https://github.com/rtk-community/rtkc-station/releases>. La
version candidate 1.0.0-rc.1 y est publiée depuis le 23 décembre 2026. Il n'y a pas encore de
version définitive : sans numéro, le script ne trouve rien ; il faut donner celui de la version
candidate (`--version 1.0.0-rc.1`). Deux autres voies restent possibles : `--from-source`
(construction de la Station C sur place : gcc 14 ou clang 18, donc Raspberry Pi OS fondé sur
Debian 13 ou plus récent ; quelques minutes) ou `--binary <fichier>`. Source :
`deploy/station/install.sh`, `INSTALL.md`, `docs/station/INSTALLATION.md` § 5.

## 4. Remplacer RTKBase sur le même Pi

**Vous venez de RTKBase ? Récupérez d'abord `settings.conf` : flasher efface la carte.** Avec une carte
neuve, donnez ce fichier à la Station au premier écran (« J'ai déjà un fichier de réglages »). Sans
changer de carte :

```bash
sudo bash install.sh --replace-rtkbase
```

1. Le script reprend la configuration de RTKBase (port du récepteur, position, antenne, casters
   en service).
2. Il la **vérifie avant** d'arrêter quoi que ce soit.
3. Après votre confirmation, il **arrête** RTKBase (sans le désinstaller).
4. Si la Station ne reçoit pas le récepteur dans les 60 secondes, **retour automatique** à
   RTKBase.

Retour à RTKBase à tout moment : `sudo bash install.sh --rollback`.

Cette commande ne sert qu'une fois : relancée quand RTKBase est déjà remplacé, elle est refusée et
rien ne change. Pour mettre à jour la Station, voir § 7.

Source : `docs/station/INSTALLATION.md` § 2.

## 5. Relier la Station au hub

1. Dans la Station : **Réglages › Station › Hub**, puis **Relier la station au hub** : adresse
   du hub, récepteurs à suivre, **Lancer l'appairage**.
2. La Station affiche un **code**.
3. Sur le hub, un administrateur ouvre **Bases › Appairages › Demandes**, compare le code, puis
   **Accepter**.
4. La Station redémarre quelques secondes et affiche **Relié au hub**.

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

- Mise à jour : relancez `sudo bash install.sh`, sans `--replace-rtkbase` ; la configuration est
  gardée.
- Désinstaller : `sudo bash install.sh --uninstall` (configuration gardée), ou
  `--uninstall --purge` (tout effacé, après confirmation).
- Mot de passe de la Station oublié : `sudo rtkc-station --reset-password`. La commande demande le
  nouveau mot de passe (réponse vide : elle en tire un et l'affiche une fois), l'enregistre sous le
  compte du service et relance la Station ; tous les appareils sont déconnectés.

Source : `docs/station/INSTALLATION.md` § 4, `docs/manuel/fr/manuel.md` § 12.

## 8. Ce qui est éteint par défaut

- **Liste des antennes de l'IGS** : aucun téléchargement sans votre « oui » (installation ou
  Réglages › Station).
- **Mode pro** : la Station démarre en mode simple ; le mode pro ne s'allume qu'au deuxième
  récepteur ou par le réglage.
- **Liaison au hub** : rien n'est envoyé à un hub avant l'appairage.
- **Mise à jour du firmware du récepteur par le hub** : rien ne se passe tant que
  `receiver_updates = true` et la clé de publication du hub ne sont pas écrits dans la section
  `[hub]` de `station.toml`.
- **Sauvegarde chiffrée** : seulement si vous remplissez la section `[backup]` de `station.toml`.
- **Relais vers la page du récepteur** : ouvert seulement à la demande, refermé au bout de
  30 minutes.
- **SNMP** : seulement s'il est réglé.
- **Lecture protégée par mot de passe** : par défaut, la page se lit librement sur le réseau local
  (case « Demander aussi le mot de passe pour lire »).

Source : `deploy/station/install.sh`, `docs/exploitation/station-unique.md`,
`docs/exploitation.md` (Firmware des récepteurs), `docs/manuel/fr/manuel.md` § 14.

## 9. Ce que le dépôt ne précise pas, ou n'a pas essayé

- Le programme unique (mode simple et mode pro) n'a pas été essayé sur un vrai Raspberry Pi,
  avec de vrais récepteurs et un vrai hub.
- L'installation en ligne de la version candidate 1.0.0-rc.1 sur un vrai Raspberry Pi.

Source : `docs/exploitation/station-unique.md` § 6.
