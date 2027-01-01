<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Image système : une carte prête à l'emploi

Une **image** contient Debian 13 (64 bits) et la Station déjà installée. On la copie sur une carte
microSD, on branche le câble réseau, et la page de la Station répond.

**État : à l'essai.** Aucune image n'est publiée et aucune n'a encore démarré sur une vraie carte.
La construction contrôle chaque image et la démarre dans un émulateur ; cela ne prouve ni
l'amorçage, ni le réseau, ni l'USB des vraies cartes.

| Image | Cartes |
| --- | --- |
| `raspberry-pi` | Raspberry Pi 3B, 3B+, 4, 5 |
| `orange-pi-zero3` | Orange Pi Zero 3 |

**Réseau par câble seulement, en IPv4.** Le Wi-Fi n'est pas configuré ; il est éteint sur Raspberry Pi.

**L'Orange Pi Zero 3 n'affiche rien sur un écran HDMI**, même quand elle marche : son noyau Debian ne
gère pas cette sortie. Sur cette carte, tout se fait par le réseau.

## Mise en route

1. Copier l'image `.img.xz` sur une microSD de 8 Go ou plus, avec
   [balenaEtcher](https://etcher.balena.io) ou Raspberry Pi Imager (« image personnalisée », sans
   ses réglages : ils sont ignorés). Tout le contenu de la carte est effacé.
2. Mettre la carte, brancher le **câble réseau**, le récepteur, puis l'alimentation. Le premier
   démarrage prend quelques minutes.
3. Depuis un ordinateur du même réseau, ouvrir **<http://rtkc-station.local:8080>**. Si le nom ne
   répond pas, prendre l'adresse donnée par la box, ou par l'écran d'un Raspberry Pi.
4. L'Accueil s'ouvre sans mot de passe sur le réseau local de confiance, même si le récepteur
   est absent. Consultez « Pour commencer » pour suivre la détection ou reprendre un fichier.
5. Pour accéder à la page à distance, choisissez d'abord un mot de passe dans
   Système › Machine. Vous pouvez aussi l'exiger en local.

Avec cette image, branchez le récepteur **en USB**. Un port série réservé à la console
peut servir au démarrage de la carte. La Station écarte les consoles déclarées par le
noyau. Si seul systemd ouvre un terminal sur le port, la liste du noyau peut l'omettre.

## Compte Linux d'origine

| Nom | Mot de passe |
| --- | --- |
| `basegnss` | `basegnss!` |

Il sert par SSH, depuis le réseau local seulement, et sur l'écran d'un Raspberry Pi (clavier
français). `sudo` demande ce même mot de passe ; le compte root est fermé.

**Ce mot de passe est public : le changer avec la commande `passwd`, même si l'on ne se sert pas de
SSH.**

Facultatif, avant de démarrer la carte : ouvrir sa partition `RTKC-BOOT`, copier
`rtkc-station.txt.exemple` sous le nom `rtkc-station.txt` et y mettre une **clé SSH publique** pour
ce compte, ou un autre nom de machine (minuscules, chiffres et tirets seulement). Le fichier est lu
une fois, puis effacé. Un mot de passe y est refusé. Une seule erreur fait refuser tout le fichier ;
la raison : `journalctl -u rtkc-premier-demarrage`.

**Stockage conseillé.** La Station fonctionne sur carte SD. Les enregistrements jour et nuit et
les calculs de position écrivent souvent sur le disque. Pour limiter l’usure de la carte, préférez
un **SSD sur le port USB 3 bleu** ou un **NVMe** si la machine le permet. Installez si possible
le système et les enregistrements sur ce disque. Sinon, gardez le système sur la carte et placez
les enregistrements et les fichiers de calcul sur le disque. Utilisez l’alimentation officielle du
Raspberry Pi. Gardez une sauvegarde des réglages sur un autre support.

## Ce qui est réglé d'avance

- Pare-feu fermé, sauf l'interface, les sorties locales et SSH depuis le réseau local.
- Heure par NTP. Journal gardé sur la carte, 100 Mo au plus.
- La carte s'agrandit seule au premier démarrage ; chaque carte tire ses propres clés.
- **Correctifs de Debian posés seuls chaque jour**, sans redémarrage. Le noyau et ce qui fait
  démarrer la carte ne changent jamais seuls : de temps en temps, faire `sudo apt update` puis
  `sudo apt full-upgrade`, ou la mise à jour depuis la page de la Station, et redémarrer. Sur
  Orange Pi, U-Boot ne se met pas à jour.
- **La Station elle-même ne se met pas à jour avec Debian** : voir « Mise à jour d'une Station seule »
  dans [`INSTALL.md`](../INSTALL.md). Si un script d'une version plus ancienne demande « Tout
  fonctionne ? » à propos du pare-feu, répondre `o` : sinon, il le retire.
- Versions exactes : `/etc/rtkc-image`. Licences : `/usr/share/doc/rtkc-station-image/` et
  [`THIRD_PARTY.md`](../THIRD_PARTY.md), § 5.

## Construire une image

Sur GitHub : **Actions › images › Run workflow** (version de la Station à indiquer, ou rien pour la
plus récente, candidate comprise). Il faut une version **après la 1.0.0-rc.2** : celle-ci demande encore
un code, et la tâche devient rouge. Les images et leurs empreintes SHA-256 restent sept jours dans
les fichiers de l'exécution. **Une tâche rouge veut dire : ne pas utiliser cette image** ; sa
console est dans `demarrage-<carte>`. Rien n'est publié.

Sur une machine Debian 13 (arm64 de préférence), avec les paquets listés dans
[`images.yml`](../.github/workflows/images.yml) :

```sh
sudo deploy/station/image/construire.sh orange-pi-zero3 sortie --paquet rtkc-station-c-X.Y.Z-aarch64-unknown-linux-musl.tar.gz
```

```sh
sudo deploy/station/image/essai-demarrage.sh sortie/<image>.img virt journaux     # raspi3b pour Raspberry Pi
```

```sh
sudo deploy/station/image/essai-local.sh <paquet de cette machine>  # sans Debian ni carte
```

`construire.sh` arrête tout si un pilote, le device tree ou le noyau attendu manque : l'image d'une
carte mal gérée par Debian n'existe pas.

Le paquet doit être à côté de ses fichiers `SHA256SUMS` et `SHA256SUMS.sig` : la signature est
vérifiée avec la clé du dépôt avant tout usage.

## À vérifier sur une vraie carte

Pour **chaque** modèle, avant toute publication :

- [ ] la carte démarre depuis la microSD, à froid, dix fois de suite ;
- [ ] Ethernet : adresse reçue, débit normal, câble débranché puis rebranché ;
- [ ] `rtkc-station.local` répond depuis Windows, macOS, Linux et un téléphone ;
- [ ] Accueil ouvert sans mot de passe en local, avec et sans récepteur, connexion `basegnss` par SSH
- [ ] sur Raspberry Pi, l'écran HDMI indique l'adresse de la page et la connexion marche au clavier USB
- [ ] mise à jour de la Station avec `install.sh` : aucune question sur le pare-feu, qui reste chargé ;
- [ ] un vrai récepteur est vu sur **chaque** prise USB, puis débranché et rebranché ;
- [ ] détection du premier récepteur, enregistrement et choix de la position vérifiés
- [ ] accès distant refusé avant le choix du mot de passe, option de protection locale vérifiée
- [ ] une heure de corrections vers un caster d'essai après configuration explicite
- [ ] `rtkc-station.txt` avec clé : SSH marche, fichier effacé ;
- [ ] redémarrage et arrêt depuis la page ; coupure de courant en marche ;
- [ ] `apt full-upgrade` avec un nouveau noyau, puis redémarrage ;
- [ ] heure juste après un démarrage sans réseau, puis réseau rebranché ;
- [ ] température et mémoire après une journée.
