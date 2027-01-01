<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Station de RTK Community

*[English version (short)](README.en.md)*

La **Station de RTK Community** est le logiciel libre d'une **base GNSS RTK**. Elle tourne sur un
Raspberry Pi, ou sur toute machine Linux avec systemd. Son travail :

- lire le récepteur GNSS ;
- envoyer ses corrections (RTCM 3) vers un ou plusieurs casters NTRIP ;
- offrir une page web locale pour la régler et la surveiller.

Elle s'adresse à toute personne qui installe une base RTK (chez soi, sur une exploitation
agricole, sur le toit d'une mairie ou d'une entreprise), aux utilisateurs de RTKBase qui veulent
passer à la Station sans tout refaire, et aux réseaux de bases qui veulent suivre leurs Stations
depuis un hub. Elle fonctionne seule, ou reliée au **Hub de RTK Community**
([`rtk-community/rtkc-hub`](https://github.com/rtk-community/rtkc-hub)).

![Page d'état de la Station : récepteurs, carte du ciel, force du signal, position, liaisons](docs/captures/station-accueil.png)

*Maquette de la page d'état. Toutes les valeurs sont inventées ; l'écran du logiciel peut
différer.*

## Une seule Station, tout compris

Il n'y a qu'**un seul programme**, `rtkc-station`, et toutes ses fonctions sont disponibles
d'origine : jusqu'à **4 récepteurs** sur une même antenne, l'enregistrement horaire, l'entrée de
secours, le contrôle croisé entre récepteurs et tous les casters. Une installation neuve
**commence avec un récepteur** ; on ajoute les autres quand on les branche, et le rôle de chacun
(principal, secours, contrôle croisé, enregistrement) se choisit à la main : rien n'est attribué
automatiquement.

Il n'y a plus d'éditions séparées, ni de mode simple ou pro. Une installation faite avec l'une des
deux anciennes éditions (« Station » ou « Station Master ») garde tous ses réglages et toutes ses fonctions ; une ancienne clé `mode`
de `station.toml` est acceptée et sans effet.

## Ce qu'elle fait

- Envoie les corrections en **NTRIP 1 ou 2**, avec TLS si le caster le permet, vers un ou
  plusieurs casters.
- Sert les rovers du site par des **sorties locales** : caster NTRIP local, serveur TCP, port
  série (pour une radio).
- **Enregistre** les données en RINEX et en RTCM. L'enregistrement s'arrête et se reprend sans couper la diffusion.
- **Compare** en continu plusieurs récepteurs branchés sur la même antenne et signale un
  récepteur lu deux fois, une bande affaiblie ou des satellites manquants
  ([`docs/guides/fonction-controle-croise.md`](docs/guides/fonction-controle-croise.md)).
- Le [journal des relèves](docs/guides/fonction-journal-releve.md) de Vigie indique quand
  une chaîne a perdu son secours et si les sorties ont continué à diffuser les observations.
- **Reprend une installation RTKBase** : réglages repris et vérifiés avant d'arrêter quoi que ce
  soit, retour à RTKBase possible à tout moment (`--rollback`), et retour automatique si la
  Station ne reçoit pas le récepteur dans les 60 secondes.
- **Sauvegarde chiffrée** (`age`) de sa configuration et de ses mots de passe, éteinte par défaut
  ([`docs/guides/sauvegarde-station.md`](docs/guides/sauvegarde-station.md)).
- Pour [relier la Station au hub](docs/guides/liaison-station.md), saisissez son adresse puis cliquez
  sur **Relier**. Les invitations par fichier restent disponibles. Les **mises à jour**
  venues du hub sont signées (Ed25519), éteintes tant que vous ne les autorisez pas, et la Station
  revient d'elle-même à l'ancienne version si la nouvelle démarre mal ou si la base ne diffuse
  plus comme avant.
- **En ligne de commande seulement** (pas encore dans la page) : calcule la position de la base sur une
  journée de mesures ; un [second calcul facultatif](docs/guides/second-calcul-pride.md) par PRIDE PPP-AR
  peut la vérifier. Rien n'est appliqué ni envoyé.
- Page web en français ou en anglais.

## Récepteurs : ce qui est pris en charge

| | État |
| --- | --- |
| Récepteur qui envoie du **RTCM 3** (MSM, 1005, éphémérides) | pris en charge : c'est le cas normal |
| Données brutes **u-blox (UBX)** et **Septentrio (SBF)**, converties par la Station | écrit, **pas encore essayé sur du matériel** |
| Format propriétaire brut **Unicore** | **non pris en charge** : régler le récepteur en RTCM 3 |
| Réglage d'un récepteur neuf depuis la page ou par `rtkc-station --apply-profile` (chaque commande montrée avant l'envoi) | écrit, **pas encore essayé sur du matériel** |

**Matériel vu en service**, en relais RTCM 3 seulement (aucune commande envoyée au récepteur) :
**Septentrio mosaic-X5**, **Unicore UM980** et **u-blox X20P**. Tout autre récepteur, et toute
autre fonction ci-dessus, n'a **pas été essayé sur du matériel**. Une base mal réglée peut
envoyer de mauvaises corrections aux rovers : vérifiez vos réglages avant la mise en service.

## État du projet

**Expérimental.** Le programme est écrit en **C23** (`c_port/station*`) ; chaque partie est
comparée, au bit près, à une version de référence en Rust figée ([`oracle/`](oracle/README.md)),
qui sert seulement aux essais et n'est jamais livrée. Les essais tournent sur une seule machine,
avec de faux récepteurs, de faux casters et un faux hub sur 127.0.0.1.

**Version candidate actuelle : 1.0.0-rc.2**, pour essais ([notes de version](docs/notes-de-version/1.0.0-rc.2.md)).
Elle remplace la 1.0.0-rc.1 et corrige des défauts importants. Ses paquets sont signés ; la façon de
les vérifier est dans [docs/publication.md](docs/publication.md).

**Il n'y a pas encore de version définitive.** Pour passer de la 1.0.0-rc.1 à la 1.0.0-rc.2, suivez
les notes de version.

**Installation vue sur une vraie machine** : Raspberry Pi 5 sous Armbian (Debian 13), 1.0.0-rc.2 en
ligne avec `--sans-pare-feu` ; le service tourne et la page répond. Aucun récepteur n'y était branché.

## Installation

**Stockage conseillé.** La Station fonctionne sur carte SD. Les enregistrements jour et nuit et
les calculs de position écrivent souvent sur le disque. Pour limiter l’usure de la carte, préférez
un **SSD sur le port USB 3 bleu** ou un **NVMe** si la machine le permet. Installez si possible
le système et les enregistrements sur ce disque. Sinon, gardez le système sur la carte et placez
les enregistrements et les fichiers de calcul sur le disque. Utilisez l’alimentation officielle du
Raspberry Pi. Gardez une sauvegarde des réglages sur un autre support.

Il faut une machine Linux avec systemd (Raspberry Pi, PC, serveur ; Debian, Ubuntu, Raspberry Pi OS,
Armbian…) et un accès à Internet. Sur un système minimal, installez d'abord les outils du script :

```sh
sudo apt update
```

```sh
sudo apt install -y curl openssl python3 less
```

Puis installez la version candidate :

```sh
curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/v1.0.0-rc.2/deploy/station/install.sh
```

```sh
less install.sh                                   # le lire avant de le lancer
```

```sh
sudo bash install.sh --version 1.0.0-rc.2
```

- Le script télécharge le paquet de votre machine, **vérifie sa signature** et l'installe ; rien n'est
  à compiler. Le numéro est obligatoire tant qu'il n'y a pas de version définitive ; il est aussi dans
  l'adresse du script, car chaque version s'installe avec le sien.
- Il demande si la Station peut télécharger la liste des antennes de l'IGS (réponse par défaut :
  non).
- Il pose un pare-feu, puis demande si votre accès marche toujours. Ouvrez une deuxième session
  SSH, puis **répondez `o`** : avec « Entrée » ou sans réponse en 2 minutes, le pare-feu est
  retiré. `--sans-pare-feu` pour s'en passer.
- Il crée le compte système `rtkc`, les dossiers `/etc/rtkc-station` et `/var/lib/rtkc-station`,
  et un service systemd durci. Toutes les options : `bash install.sh --help`.

Depuis un appareil du même réseau, ouvrez `http://<adresse de la machine>:8080`.
Avec la **1.0.0-rc.2** installée ci-dessus, l'assistant demande un code. Le script l'affiche
à la fin et vous pouvez le retrouver avec `sudo journalctl -u rtkc-station`.

La version de développement ouvre directement l'Accueil, même sans récepteur. Branchez
un récepteur USB ou choisissez « J'ai déjà un fichier de réglages ». La Station peut ajouter
le premier récepteur et enregistrer ses mesures. Vous décidez de la position et de la diffusion.
Sur un réseau local de confiance, l'accès direct est libre par défaut. Dans Système › Machine,
vous pouvez choisir un mot de passe pour l'accès à distance et l'exiger aussi en local.

**Mettre à jour** : relancez ces commandes avec le nouveau numéro aux deux endroits et vos options
(`--sans-pare-feu` par exemple). Les réglages sont gardés.

**Remplacer RTKBase** : `sudo bash install.sh --version 1.0.0-rc.2 --replace-rtkbase` ; pour y
revenir : `sudo bash install.sh --rollback`. Si le récepteur n'envoie pas encore du RTCM 3 (par
exemple le format brut d'Unicore), la reprise s'arrête et RTKBase reste en service.

**Hors ligne.** Vérifiez d’abord la signature et l’empreinte du paquet
[selon le guide de publication](docs/publication.md). Utilisez `--binary` uniquement avec le
programme extrait de ce paquet vérifié. Cette option ne refait pas le contrôle.

Sans systemd, une image de conteneur est prévue : [`deploy/station/conteneur/`](deploy/station/conteneur/README.md).

## Documentation

| Page | Contenu |
| --- | --- |
| [`INSTALL.md`](INSTALL.md) | options de l'installeur, construire et essayer depuis les sources |
| [`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md) | installation détaillée, reprise de RTKBase, plusieurs récepteurs |
| [`docs/images.md`](docs/images.md) | image Debian 13 à copier sur une carte microSD, pour Raspberry Pi et Orange Pi Zero 3 (à l'essai, rien de publié) |
| [`docs/guides/`](docs/guides/) | guides : installation sur Raspberry Pi, sauvegarde, contrôle croisé, antennes IGS, OSNMA |
| [`docs/contrat-api/README.md`](docs/contrat-api/README.md) | contrat d'API entre la Station et un hub |
| [`CHANGELOG.md`](CHANGELOG.md) | notes de version |
| [`THIRD_PARTY.md`](THIRD_PARTY.md) | composants d'autres projets, avec leur licence |

## Licence

**GNU Affero General Public License, version 3 ou ultérieure** (AGPL-3.0-or-later) : texte
complet dans [`LICENSE`](LICENSE). Les composants d'autres projets sont listés avec leur licence
dans [`THIRD_PARTY.md`](THIRD_PARTY.md) ; les dépendances de la version Rust de référence dans
[`docs/tiers-rust.md`](docs/tiers-rust.md).

La Station n'embarque aucune donnée de l'IGS (International GNSS Service). Si vous l'allumez
(éteint par défaut), elle télécharge le fichier des antennes `igs20.atx` de l'IGS pour la liste
des antennes de la page de réglage ; sinon le nom de l'antenne se saisit à la main. Citation
recommandée par l'IGS :

> Johnston, G., Riddell, A., Hausler, G. (2017). The International GNSS Service. In: Teunissen,
> P.J.G., Montenbruck, O. (eds), *Springer Handbook of Global Navigation Satellite Systems*,
> pp. 967–982. Springer, Cham. https://doi.org/10.1007/978-3-319-42928-1_33

## Contribuer

Pour signaler un problème, ouvrez une issue. Les demandes de fusion (pull requests) extérieures sont
ouvertes, en brouillon : voir [`CONTRIBUTING.md`](CONTRIBUTING.md). Dans une issue,
donnez la version, le récepteur, ce que vous avez fait, ce que vous avez vu et ce que vous
attendiez ; ne mettez jamais de mot de passe, de clé ou de jeton. Le logiciel est fourni tel quel,
sans garantie ni support garanti, dans les termes de la licence.

## Sécurité

Ne signalez **jamais** une faille dans une issue publique : voir [`SECURITY.md`](SECURITY.md)
(signalement privé, réglages sûrs par défaut).
